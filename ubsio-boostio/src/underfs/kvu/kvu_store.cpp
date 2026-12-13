/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.

 * ubs-io is licensed under the Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *      http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A
 * PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

/*
 * kvu_* 6 方法薄透传实现：
 * 对象语义（元数据、大值直存、覆盖原子性）由 libkvapi_sim 虚拟对象存储承载，
 * 本层只做参数校验 + 设备键右填充映射 + 512 对齐读 + 错误透传 + 多设备选设备。
 * 多设备：设备列表逐块打开；Put/Get/Delete/Stat 按 key 哈希固定选中一块设备，
 * List 按设备编号依次枚举后合并回调。本层不保存任何 key 的放置记录、元数据与数据，
 * 仅按设备累计负载计数（KvuDevStat，运行观测用）。
 * 设备访问经 KvuDevOps 抽象：产品构建（kvu_driver.cpp，dlopen libkvapi_sim）与
 * UT 构建（测试树 kvu_mock.cpp，std::map）共享本文件，保证两种形态跑同一份编排逻辑。
 */

#include "kvu_internal.h"

#include <cstring>
#include <new>

#include "bio_log.h"

namespace ock {
namespace bio {
namespace kvu {
namespace {
/* 迭代器 key 缓冲：单条记录 [uint32 klen][key bytes]，klen 为小端（自洽 ABI，
 * sim 与本文件共享同一约定）。缓冲在记录上限外多留 1 字节终止符：255 字节满
 * 记录恰好占满 KVU_ITER_REC_MAX 且无内嵌 NUL，回调按 C 字符串语义恢复用户键
 * 需 '\0' 兜底。 */
constexpr uint32_t KVU_ITER_REC_MAX = sizeof(uint32_t) + KVU_KEY_MAX;
constexpr uint32_t KVU_ITER_BUF_MAX = KVU_ITER_REC_MAX + 1;

inline uint64_t AlignDown(uint64_t v, uint64_t align)
{
    return v / align * align;
}

/* 逗号分隔设备列表的就地切分视图：buf 为配置串的可写副本（逗号已替换为 '\0'），
 * names 指向各设备名，书写顺序即设备编号。 */
struct DeviceList {
    char *buf{nullptr};
    const char **names{nullptr};
    uint32_t count{0};

    DeviceList() = default;
    DeviceList(const DeviceList &) = delete;
    DeviceList &operator=(const DeviceList &) = delete;
    ~DeviceList()
    {
        delete[] names;
        delete[] buf;
    }
};

/* 切分设备列表（不 trim，设备名原样使用）：含空条目（首/尾/连续逗号）、含空白字符的条目
 * 或重复设备名返回 BIO_INVALID_PARAM，内存不足返回 BIO_ALLOC_FAIL。 */
BResult SplitDeviceList(const char *device, DeviceList &list)
{
    size_t len = strlen(device);
    list.buf = new (std::nothrow) char[len + 1];
    if (list.buf == nullptr) {
        return BIO_ALLOC_FAIL;
    }
    memcpy(list.buf, device, len + 1);

    /* 第一遍：计数并拒绝空条目（尾随逗号在下一轮以空条目被拒绝） */
    uint32_t count = 0;
    for (char *cur = list.buf;;) {
        char *seg = cur;
        while (*cur != '\0' && *cur != ',') {
            cur++;
        }
        if (cur == seg) {
            LOG_ERROR("kvu device list has empty entry.");
            return BIO_INVALID_PARAM;
        }
        /* 设备名不含空白字符：逗号后带空格属常见配置笔误，静默接受会注册成另一个设备名 */
        for (char *q = seg; q != cur; q++) {
            if (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n' || *q == '\v' || *q == '\f') {
                LOG_ERROR("kvu device list entry has whitespace, index:" << count << ".");
                return BIO_INVALID_PARAM;
            }
        }
        count++;
        if (*cur == '\0') {
            break;
        }
        cur++;
    }

    list.names = new (std::nothrow) const char *[count];
    if (list.names == nullptr) {
        return BIO_ALLOC_FAIL;
    }
    list.count = count;

    /* 第二遍：就地切分（列表已校验，恰好 count 个条目） */
    char *cur = list.buf;
    for (uint32_t i = 0; i < count; i++) {
        list.names[i] = cur;
        while (*cur != '\0' && *cur != ',') {
            cur++;
        }
        if (*cur == ',') {
            *cur++ = '\0';
        }
    }

    /* 重复设备名：同一设备被配置两次没有意义，且部分载体重复打开直接报错 */
    for (uint32_t i = 1; i < count; i++) {
        for (uint32_t j = 0; j < i; j++) {
            if (strcmp(list.names[i], list.names[j]) == 0) {
                LOG_ERROR("kvu device list has duplicate device:" << list.names[i] << ".");
                return BIO_INVALID_PARAM;
            }
        }
    }
    return BIO_OK;
}

/* 按 key 哈希选定设备（设备数 >= 1 由 kvu_init 保证），devIdx 带回设备编号（日志用） */
inline KvuDevHdl &SelectDev(kvu_ctx_t *ctx, const char *key, uint32_t keyLen, uint32_t &devIdx)
{
    devIdx = KvuDevIndexOf(key, keyLen, ctx->devCount);
    return ctx->devs[devIdx];
}

/* 单设备枚举：返回 BIO_OK 表示该设备枚举完毕（stopped 为真表示回调要求提前停止），
 * BIO_UFS_IOERR 表示设备错误。rec 为调用方分配的记录缓冲（KVU_ITER_BUF_MAX 字节），
 * 迭代器在本函数内创建并销毁（kvu 同一时刻只持有 1 个迭代器）。 */
int ListOneDevice(KvuDevHdl &dev, uint32_t devIdx, const char *prefix, uint32_t prefixLen, uint8_t *rec,
                  kvu_list_cb cb, void *user, bool &stopped)
{
    stopped = false;
    void *iter = nullptr;
    int rc = dev.ops->iterCreate(dev.dev, dev.ks, &iter);
    if (rc != BIO_OK) {
        LOG_ERROR("kvu iter create failed, dev:" << devIdx << ", ret:" << rc << ".");
        dev.stat.failOps++;
        return BIO_UFS_IOERR;
    }

    int result = BIO_OK;
    while (true) {
        uint32_t recLen = 0;
        rc = dev.ops->iterNext(dev.dev, iter, rec, KVU_ITER_REC_MAX, &recLen);
        if (rc == BIO_NOT_EXISTS) {
            break; /* 枚举结束 */
        }
        if (rc != BIO_OK || recLen < sizeof(uint32_t)) {
            LOG_ERROR("kvu iter next failed, dev:" << devIdx << ", ret:" << rc << ".");
            dev.stat.failOps++;
            result = BIO_UFS_IOERR;
            break;
        }

        /* 解析 [uint32 klen][key bytes]（小端，自洽 ABI） */
        uint32_t devKeyLen = 0;
        memcpy(&devKeyLen, rec, sizeof(uint32_t));
        if (devKeyLen == 0 || devKeyLen > KVU_KEY_MAX || recLen < sizeof(uint32_t) + devKeyLen) {
            LOG_ERROR("kvu iter record invalid, dev:" << devIdx << ", devKeyLen:" << devKeyLen << ".");
            dev.stat.failOps++;
            result = BIO_UFS_IOERR;
            break;
        }
        const uint8_t *devKey = rec + sizeof(uint32_t);
        /* 尾随 '\0' 终止符：255 字节满记录占满记录区且无内嵌 NUL，回调按
         * C 字符串语义恢复用户键（缓冲预留的终止符字节，KVU_ITER_BUF_MAX） */
        rec[sizeof(uint32_t) + devKeyLen] = '\0';

        /* 前缀匹配（memcmp，对齐 Ceph 全量扫描 + 主机侧过滤；用户 key 为 C 字符串，
         * 右填充 '\0' 天然作为终止符，回调侧按 C 字符串语义恢复用户键） */
        if (prefixLen > 0 && (devKeyLen < prefixLen || memcmp(devKey, prefix, prefixLen) != 0)) {
            continue;
        }

        /* 对象元数据经第 17 符号补齐（与 Ceph List 逐 key rados_stat 同构） */
        uint64_t size = 0;
        uint64_t mtime = 0;
        int grc = dev.ops->getMeta(dev.dev, dev.ks, devKey, devKeyLen, &size, &mtime);
        if (grc != BIO_OK) {
            LOG_WARN("kvu list stat failed, dev:" << devIdx << ", ret:" << grc << ", devKeyLen:" << devKeyLen << ".");
            if (grc != BIO_NOT_EXISTS) {
                dev.stat.failOps++; /* 设备错误计入负载计数；缺键属正常结果不计 */
            }
            continue; /* 对齐 Ceph：坏对象跳过不中断枚举 */
        }

        /* 回调（返回非 0 立即终止，配合调用方 1000 条封顶） */
        int stop = cb(user, reinterpret_cast<const char *>(devKey), size, mtime);
        if (stop != 0) {
            stopped = true;
            break;
        }
    }
    dev.ops->iterDestroy(dev.dev, iter);
    return result;
}
} // namespace

/* ---------------- 对外 6 方法 ---------------- */

int kvu_put(kvu_ctx_t *ctx, const char *key, const void *val, uint32_t len, uint64_t mtime)
{
    /* mtime 入参忽略：写入时刻由虚拟对象存储侧记录，kvu_stat 查询 */
    (void)mtime;
    if (ctx == nullptr || key == nullptr || val == nullptr || len == 0) {
        LOG_ERROR("kvu_put invalid param, len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    uint32_t keyLen = static_cast<uint32_t>(strlen(key));
    if (keyLen == 0 || keyLen > ctx->userMaxKeyLen) {
        LOG_ERROR("kvu_put invalid key, keyLen:" << keyLen << ", max:" << ctx->userMaxKeyLen << ".");
        return BIO_INVALID_PARAM;
    }

    /* 整对象单 KV upsert（唯一设备调用；覆盖原子性由设备侧承载）。
     * 设备由 key 哈希选定：同一 key 的写、读、删、查恒落同一设备 */
    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    uint32_t devIdx = 0;
    KvuDevHdl &dev = SelectDev(ctx, key, keyLen, devIdx);
    int rc = dev.ops->store(dev.dev, dev.ks, devKey, devLen, static_cast<const uint8_t *>(val), len);
    if (rc != BIO_OK) {
        LOG_ERROR("kvu store failed, dev:" << devIdx << ", ret:" << rc << ", keyLen:" << keyLen
                  << ", len:" << len << ".");
        dev.stat.failOps++;
    } else {
        dev.stat.storeOps++;
        dev.stat.storeBytes += len;
    }
    return rc;
}

int kvu_get(kvu_ctx_t *ctx, const char *key, void *buf, uint32_t len, uint64_t off)
{
    if (ctx == nullptr || key == nullptr || buf == nullptr) {
        return BIO_INVALID_PARAM;
    }
    uint32_t keyLen = static_cast<uint32_t>(strlen(key));
    if (keyLen == 0 || keyLen > ctx->userMaxKeyLen) {
        return BIO_INVALID_PARAM;
    }
    /* len 不设 UBSIO 侧常量上限：整对象一条 KV 直存，可容纳长度以设备上报的
     * max_value_len 为准（超出由设备侧拒绝）。len == 0 合法（空读语义：off 越界
     * 读出 0 有效字节返回 BIO_OK）。len + delta 的回绕防护在下文 delta 求得后进行。 */

    /* 512 对齐下沉：align-down 设备偏移 + 读回裁剪。
     * 越界交集语义由设备 clamp 实现：off >= size 读出 0 有效字节
     * 返回 BIO_OK、末段截断到对象尾（对齐 Ceph 后端行为）。 */
    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    uint32_t devIdx = 0;
    KvuDevHdl &dev = SelectDev(ctx, key, keyLen, devIdx); /* 设备由 key 哈希选定 */
    uint64_t devOff = AlignDown(off, KVU_SNIA_ALIGN);
    uint32_t delta = static_cast<uint32_t>(off - devOff);
    /* SNIA value.offset 为 uint32（蓝本 ABI）：devOff 超出 uint32 表达域必为越界空读，
     * 按设备 clamp 语义直接返回 BIO_OK（0 有效字节），防御 uint32 截断后的错位读 */
    if (devOff > UINT32_MAX) {
        return BIO_OK;
    }
    /* len + delta 回绕防护（delta < KVU_SNIA_ALIGN）：回绕会得到错的 readCap */
    if (len > UINT32_MAX - delta) {
        LOG_ERROR("kvu_get invalid param, len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    uint32_t readCap = len + delta;

    /* delta == 0（512 对齐读，含整对象读 offset 0）：直接读入调用方缓冲，省一次
     * 同尺寸分配与拷贝（大对象读省下的量等于对象长度）；未对齐读经 bounce 裁剪。 */
    uint8_t *dst = buf;
    uint8_t *bounce = nullptr;
    if (delta != 0 || readCap == 0) {
        uint32_t cap = readCap != 0 ? readCap : KVU_SNIA_ALIGN;
        bounce = static_cast<uint8_t *>(dev.ops->malloc(cap));
        if (bounce == nullptr) {
            return BIO_ALLOC_FAIL;
        }
        dst = bounce;
    }
    uint32_t outLen = 0;
    int rc = dev.ops->retrieve(dev.dev, dev.ks, devKey, devLen, dst, readCap, &outLen, devOff);
    if (rc != BIO_OK) {
        if (bounce != nullptr) {
            dev.ops->free(bounce);
        }
        if (rc != BIO_NOT_EXISTS) {
            LOG_ERROR("kvu retrieve failed, dev:" << devIdx << ", ret:" << rc << ", keyLen:" << keyLen << ".");
            dev.stat.failOps++;
        }
        return rc; /* 含 BIO_NOT_EXISTS（缺键） */
    }
    if (bounce != nullptr) {
        uint32_t valid = outLen > delta ? outLen - delta : 0;
        memcpy(buf, bounce + delta, valid);
        dev.ops->free(bounce);
    }
    dev.stat.retrieveOps++;
    dev.stat.retrieveBytes += outLen;
    return BIO_OK;
}

int kvu_delete(kvu_ctx_t *ctx, const char *key)
{
    if (ctx == nullptr || key == nullptr) {
        return BIO_INVALID_PARAM;
    }
    uint32_t keyLen = static_cast<uint32_t>(strlen(key));
    if (keyLen == 0 || keyLen > ctx->userMaxKeyLen) {
        return BIO_INVALID_PARAM;
    }

    /* 设备键删除（kvs_delete_error 语义：缺键返回 BIO_NOT_EXISTS）；设备由 key 哈希选定，
     * 与写入时一致 */
    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    uint32_t devIdx = 0;
    KvuDevHdl &dev = SelectDev(ctx, key, keyLen, devIdx);
    int rc = dev.ops->del(dev.dev, dev.ks, devKey, devLen);
    if (rc != BIO_OK && rc != BIO_NOT_EXISTS) {
        LOG_ERROR("kvu delete failed, dev:" << devIdx << ", ret:" << rc << ", keyLen:" << keyLen << ".");
        dev.stat.failOps++;
    }
    return rc;
}

int kvu_stat(kvu_ctx_t *ctx, const char *key, uint64_t *size, uint64_t *mtime)
{
    if (ctx == nullptr || key == nullptr || size == nullptr || mtime == nullptr) {
        return BIO_INVALID_PARAM;
    }
    uint32_t keyLen = static_cast<uint32_t>(strlen(key));
    if (keyLen == 0 || keyLen > ctx->userMaxKeyLen) {
        return BIO_INVALID_PARAM;
    }

    /* 对象元数据经第 17 符号（sim 私有 ABI）；
     * 载体不支持时显式报错（数据面四方法不受影响）。设备由 key 哈希选定，与写入时一致 */
    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    uint32_t devIdx = 0;
    KvuDevHdl &dev = SelectDev(ctx, key, keyLen, devIdx);
    int rc = dev.ops->getMeta(dev.dev, dev.ks, devKey, devLen, size, mtime);
    if (rc != BIO_OK && rc != BIO_NOT_EXISTS) {
        LOG_ERROR("kvu get meta failed, dev:" << devIdx << ", ret:" << rc << ", keyLen:" << keyLen << ".");
        dev.stat.failOps++;
    }
    return rc;
}

int kvu_list(kvu_ctx_t *ctx, const char *prefix, kvu_list_cb cb, void *user)
{
    if (ctx == nullptr || cb == nullptr) {
        return BIO_INVALID_PARAM;
    }
    uint32_t prefixLen = prefix != nullptr ? static_cast<uint32_t>(strlen(prefix)) : 0;

    std::lock_guard<std::mutex> guard(ctx->lock); /* 迭代器串行复用 */

    /* 记录缓冲用 0 号设备的分配器（全部设备同源载体库，分配器等价） */
    const KvuDevOps *mem = ctx->devs[0].ops;
    uint8_t *rec = static_cast<uint8_t *>(mem->malloc(KVU_ITER_BUF_MAX));
    if (rec == nullptr) {
        return BIO_ALLOC_FAIL;
    }

    /* 按设备编号依次枚举并合并回调：回调要求停止或某台设备出错即结束，不再枚举后续设备 */
    int result = BIO_OK;
    bool stopped = false;
    for (uint32_t d = 0; d < ctx->devCount && result == BIO_OK && !stopped; d++) {
        result = ListOneDevice(ctx->devs[d], d, prefix, prefixLen, rec, cb, user, stopped);
    }
    mem->free(rec);
    return result;
}

/* ---------------- 生命周期 ---------------- */

int kvu_init(const kvu_params_t *p, kvu_ctx_t **outCtx)
{
    if (p == nullptr || outCtx == nullptr || p->device == nullptr || p->keyspace == nullptr ||
        p->device[0] == '\0' || p->keyspace[0] == '\0') {
        LOG_ERROR("kvu_init invalid param.");
        return BIO_INVALID_PARAM;
    }
    uint32_t ksLen = static_cast<uint32_t>(strlen(p->keyspace));
    if (ksLen > KVU_KEY_MAX) {
        LOG_ERROR("kvu_init keyspace too long, len:" << ksLen << ".");
        return BIO_INVALID_PARAM;
    }
    kvu_params_t params = *p;

    /* 设备列表（逗号分隔，书写顺序即设备编号）：先整体校验再打开，
     * 非法列表不会打开任何设备 */
    DeviceList list;
    BResult ret = SplitDeviceList(p->device, list);
    if (ret != BIO_OK) {
        return ret;
    }

    auto *ctx = new (std::nothrow) kvu_ctx_t();
    if (ctx == nullptr) {
        return BIO_ALLOC_FAIL;
    }
    /* key 上限固定 KVU_USER_KEY_MAX（255 = SNIA 设备 key 硬上限） */
    ctx->userMaxKeyLen = KVU_USER_KEY_MAX;
    ctx->devs = new (std::nothrow) KvuDevHdl[list.count]();
    if (ctx->devs == nullptr) {
        delete ctx;
        return BIO_ALLOC_FAIL;
    }

    /* 逐块打开（编译期选择真实驱动 / UT 内存设备）。任一设备打开失败或能力不足即失败，
     * 并经 kvu_stop 关闭此前的设备（逆序） */
    for (uint32_t i = 0; i < list.count; i++) {
#ifdef DEBUG_UT
        ret = KvuDevOpenMock(&params, list.names[i], &ctx->devs[i]);
#else
        ret = KvuDevOpenReal(&params, list.names[i], &ctx->devs[i]);
#endif
        if (ret != BIO_OK) {
            LOG_ERROR("kvu_init open device failed, dev:" << i << ", ret:" << ret << ".");
            kvu_stop(ctx);
            return ret;
        }
        ctx->devCount = i + 1; /* 已打开的设备数：回滚时 kvu_stop 据此关闭 */

        /* 设备能力下限校验：key 上限不满足直接拒绝启动。
         * value 上限不设启动门槛——超限对象由 store 报设备错误 */
        if (ctx->devs[i].maxKeyLen < KVU_USER_KEY_MAX) {
            LOG_ERROR("kvu_init device capability too low, dev:" << i
                      << ", maxKeyLen:" << ctx->devs[i].maxKeyLen << ".");
            kvu_stop(ctx);
            return BIO_UFS_IOERR;
        }
        LOG_INFO("kvu init device opened, dev:" << i << ", device:" << list.names[i]
                << ", maxValLen:" << ctx->devs[i].maxValLen << ".");
    }

    *outCtx = ctx;
    LOG_INFO("kvu init succeed, devCount:" << ctx->devCount << ".");
    return BIO_OK;
}

void kvu_stop(kvu_ctx_t *ctx)
{
    if (ctx == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(ctx->lock);
        /* 逆序关闭（与打开顺序相反），并打印各设备的负载计数 */
        for (uint32_t i = ctx->devCount; i > 0; i--) {
            KvuDevHdl &dev = ctx->devs[i - 1];
            LOG_INFO("kvu stop, dev:" << (i - 1) << ", storeOps:" << dev.stat.storeOps.load()
                    << ", storeBytes:" << dev.stat.storeBytes.load()
                    << ", retrieveOps:" << dev.stat.retrieveOps.load()
                    << ", retrieveBytes:" << dev.stat.retrieveBytes.load()
                    << ", failOps:" << dev.stat.failOps.load() << ".");
#ifdef DEBUG_UT
            KvuDevCloseMock(&dev);
#else
            KvuDevCloseReal(&dev);
#endif
        }
    }
    delete[] ctx->devs;
    delete ctx;
}
} // namespace kvu
} // namespace bio
} // namespace ock
