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
 * kvu_* 方法实现：参数校验、设备键映射、512 对齐读与按 key 选设备。
 * 对象的元数据与数据全部由设备侧承载，本层不保存任何 key 的信息。
 */

#include "kvu_internal.h"

#include <cstring>
#include <new>

#include "bio_log.h"

namespace ock {
namespace bio {
namespace kvu {
namespace {
/* 迭代器记录为 [uint32 klen][key bytes]；缓冲多留 1 字节存放 '\0'，供 255 字节的满记录作终止符。 */
constexpr uint32_t KVU_ITER_REC_MAX = sizeof(uint32_t) + KVU_KEY_MAX;
constexpr uint32_t KVU_ITER_BUF_MAX = KVU_ITER_REC_MAX + 1;

inline uint64_t AlignDown(uint64_t v, uint64_t align)
{
    return v / align * align;
}

/* 逗号分隔设备列表的就地切分视图，names 按书写顺序排列 */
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

/* 切分设备列表；含空条目、空白字符或重复设备名返回 BIO_INVALID_PARAM，内存不足返回 BIO_ALLOC_FAIL。 */
BResult SplitDeviceList(const char *device, DeviceList &list)
{
    size_t len = strlen(device);
    list.buf = new (std::nothrow) char[len + 1];
    if (list.buf == nullptr) {
        return BIO_ALLOC_FAIL;
    }
    memcpy(list.buf, device, len + 1);

    /* 第一遍：计数并校验各条目 */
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
        /* 拒绝含空白字符的条目：逗号后带空格属常见配置笔误 */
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

    /* 第二遍：就地切分 */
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

    /* 拒绝重复设备名 */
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

/* 按 key 选定设备，devIdx 带回设备编号（日志用） */
inline KvuDevHdl &SelectDev(kvu_ctx_t *ctx, const char *key, uint32_t keyLen, uint32_t &devIdx)
{
    devIdx = KvuDevIndexOf(key, keyLen, ctx->devCount);
    return ctx->devs[devIdx];
}

/* 枚举单台设备：设备错误返回 BIO_UFS_IOERR，回调要求停止时置 stopped；rec 容量为 KVU_ITER_BUF_MAX 字节。 */
int ListOneDevice(KvuDevHdl &dev, uint32_t devIdx, const char *prefix, uint32_t prefixLen, uint8_t *rec, kvu_list_cb cb,
                  void *user, bool &stopped)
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

        /* 记录格式 [uint32 klen][key bytes] */
        uint32_t devKeyLen = 0;
        memcpy(&devKeyLen, rec, sizeof(uint32_t));
        if (devKeyLen == 0 || devKeyLen > KVU_KEY_MAX || recLen < sizeof(uint32_t) + devKeyLen) {
            LOG_ERROR("kvu iter record invalid, dev:" << devIdx << ", devKeyLen:" << devKeyLen << ".");
            dev.stat.failOps++;
            result = BIO_UFS_IOERR;
            break;
        }
        const uint8_t *devKey = rec + sizeof(uint32_t);
        /* 补 '\0' 终止符（缓冲已预留该字节） */
        rec[sizeof(uint32_t) + devKeyLen] = '\0';

        /* 前缀匹配在主机侧完成 */
        if (prefixLen > 0 && (devKeyLen < prefixLen || memcmp(devKey, prefix, prefixLen) != 0)) {
            continue;
        }

        /* 逐对象查询元数据 */
        uint64_t size = 0;
        uint64_t mtime = 0;
        int grc = dev.ops->getMeta(dev.dev, dev.ks, devKey, devKeyLen, &size, &mtime);
        if (grc != BIO_OK) {
            LOG_WARN("kvu list stat failed, dev:" << devIdx << ", ret:" << grc << ", devKeyLen:" << devKeyLen << ".");
            if (grc != BIO_NOT_EXISTS) {
                dev.stat.failOps++; /* 缺键不计入设备错误 */
            }
            continue; /* 查询失败的对象跳过，不中断枚举 */
        }

        /* 回调返回非 0 即终止 */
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
    /* mtime 入参忽略，写入时刻由设备侧记录 */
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

    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    uint32_t devIdx = 0;
    KvuDevHdl &dev = SelectDev(ctx, key, keyLen, devIdx);
    int rc = dev.ops->store(dev.dev, dev.ks, devKey, devLen, static_cast<const uint8_t *>(val), len);
    if (rc != BIO_OK) {
        LOG_ERROR("kvu store failed, dev:" << devIdx << ", ret:" << rc << ", keyLen:" << keyLen << ", len:" << len
                                           << ".");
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
    /* len 不设上限；len == 0 合法（空读）。 */

    /* 设备偏移须 512 对齐：向下对齐后多读，再裁掉头部 delta 字节；越界部分截断。 */
    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    uint32_t devIdx = 0;
    KvuDevHdl &dev = SelectDev(ctx, key, keyLen, devIdx);
    uint64_t devOff = AlignDown(off, KVU_SNIA_ALIGN);
    uint32_t delta = static_cast<uint32_t>(off - devOff);
    /* 设备偏移为 uint32；超出时必为越界读，直接返回 BIO_OK */
    if (devOff > UINT32_MAX) {
        return BIO_OK;
    }
    /* 防止 len + delta 回绕 */
    if (len > UINT32_MAX - delta) {
        LOG_ERROR("kvu_get invalid param, len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    uint32_t readCap = len + delta;

    /* 已对齐的非空读直接读入调用方缓冲，否则经 bounce buffer 中转 */
    uint8_t *dst = static_cast<uint8_t *>(buf);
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
        return rc;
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

    /* 记录缓冲用 0 号设备的分配器（各设备分配器等价） */
    const KvuDevOps *mem = ctx->devs[0].ops;
    uint8_t *rec = static_cast<uint8_t *>(mem->malloc(KVU_ITER_BUF_MAX));
    if (rec == nullptr) {
        return BIO_ALLOC_FAIL;
    }

    /* 逐台设备枚举；回调要求停止或设备出错即结束 */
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
    if (p == nullptr || outCtx == nullptr || p->device == nullptr || p->keyspace == nullptr || p->device[0] == '\0' ||
        p->keyspace[0] == '\0') {
        LOG_ERROR("kvu_init invalid param.");
        return BIO_INVALID_PARAM;
    }
    uint32_t ksLen = static_cast<uint32_t>(strlen(p->keyspace));
    if (ksLen > KVU_KEY_MAX) {
        LOG_ERROR("kvu_init keyspace too long, len:" << ksLen << ".");
        return BIO_INVALID_PARAM;
    }
    kvu_params_t params = *p;

    /* 设备列表先整体校验，非法时不打开任何设备 */
    DeviceList list;
    BResult ret = SplitDeviceList(p->device, list);
    if (ret != BIO_OK) {
        return ret;
    }

    auto *ctx = new (std::nothrow) kvu_ctx_t();
    if (ctx == nullptr) {
        return BIO_ALLOC_FAIL;
    }
    ctx->userMaxKeyLen = KVU_USER_KEY_MAX;
    ctx->devs = new (std::nothrow) KvuDevHdl[list.count]();
    if (ctx->devs == nullptr) {
        delete ctx;
        return BIO_ALLOC_FAIL;
    }

    /* 逐台打开；任一设备失败即经 kvu_stop 关闭已打开的设备 */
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
        ctx->devCount = i + 1; /* kvu_stop 据此关闭已打开的设备 */

        /* 设备 key 上限不足则拒绝启动；value 上限不作启动校验，超长由写路径报错 */
        if (ctx->devs[i].maxKeyLen < KVU_USER_KEY_MAX) {
            LOG_ERROR("kvu_init device capability too low, dev:" << i << ", maxKeyLen:" << ctx->devs[i].maxKeyLen
                                                                 << ".");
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
        /* 逆序关闭并打印负载计数 */
        for (uint32_t i = ctx->devCount; i > 0; i--) {
            KvuDevHdl &dev = ctx->devs[i - 1];
            LOG_INFO("kvu stop, dev:" << (i - 1) << ", storeOps:" << dev.stat.storeOps.load() << ", storeBytes:"
                                      << dev.stat.storeBytes.load() << ", retrieveOps:" << dev.stat.retrieveOps.load()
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
