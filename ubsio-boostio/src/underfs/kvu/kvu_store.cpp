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
 * 本层只做参数校验 + 设备键右填充映射 + 512 对齐读 + 错误透传。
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

    /* 整对象单 KV upsert（唯一设备调用；覆盖原子性由设备侧承载） */
    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    int rc = ctx->dev.ops->store(ctx->dev.dev, ctx->dev.ks, devKey, devLen,
                                 static_cast<const uint8_t *>(val), len);
    if (rc != BIO_OK) {
        LOG_ERROR("kvu store failed, ret:" << rc << ", keyLen:" << keyLen << ", len:" << len << ".");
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
        bounce = static_cast<uint8_t *>(ctx->dev.ops->malloc(cap));
        if (bounce == nullptr) {
            return BIO_ALLOC_FAIL;
        }
        dst = bounce;
    }
    uint32_t outLen = 0;
    int rc = ctx->dev.ops->retrieve(ctx->dev.dev, ctx->dev.ks, devKey, devLen, dst, readCap,
                                    &outLen, devOff);
    if (rc != BIO_OK) {
        if (bounce != nullptr) {
            ctx->dev.ops->free(bounce);
        }
        return rc; /* 含 BIO_NOT_EXISTS（缺键） */
    }
    if (bounce != nullptr) {
        uint32_t valid = outLen > delta ? outLen - delta : 0;
        memcpy(buf, bounce + delta, valid);
        ctx->dev.ops->free(bounce);
    }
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

    /* 单设备键删除（kvs_delete_error 语义：缺键返回 BIO_NOT_EXISTS） */
    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    return ctx->dev.ops->del(ctx->dev.dev, ctx->dev.ks, devKey, devLen);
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
     * 载体不支持时显式报错（数据面四方法不受影响） */
    uint8_t devKey[KVU_KEY_MAX];
    uint32_t devLen = EncDevKey(key, keyLen, devKey);
    int rc = ctx->dev.ops->getMeta(ctx->dev.dev, ctx->dev.ks, devKey, devLen, size, mtime);
    if (rc != BIO_OK && rc != BIO_NOT_EXISTS) {
        LOG_ERROR("kvu get meta failed, ret:" << rc << ", keyLen:" << keyLen << ".");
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

    void *iter = nullptr;
    int rc = ctx->dev.ops->iterCreate(ctx->dev.dev, ctx->dev.ks, &iter);
    if (rc != BIO_OK) {
        LOG_ERROR("kvu iter create failed, ret:" << rc << ".");
        return BIO_UFS_IOERR;
    }

    uint8_t *rec = static_cast<uint8_t *>(ctx->dev.ops->malloc(KVU_ITER_BUF_MAX));
    if (rec == nullptr) {
        ctx->dev.ops->iterDestroy(ctx->dev.dev, iter);
        return BIO_ALLOC_FAIL;
    }

    int result = BIO_OK;
    while (true) {
        uint32_t recLen = 0;
        rc = ctx->dev.ops->iterNext(ctx->dev.dev, iter, rec, KVU_ITER_REC_MAX, &recLen);
        if (rc == BIO_NOT_EXISTS) {
            break; /* 枚举结束 */
        }
        if (rc != BIO_OK || recLen < sizeof(uint32_t)) {
            LOG_ERROR("kvu iter next failed, ret:" << rc << ".");
            result = BIO_UFS_IOERR;
            break;
        }

        /* 解析 [uint32 klen][key bytes]（小端，自洽 ABI） */
        uint32_t devKeyLen = 0;
        memcpy(&devKeyLen, rec, sizeof(uint32_t));
        if (devKeyLen == 0 || devKeyLen > KVU_KEY_MAX || recLen < sizeof(uint32_t) + devKeyLen) {
            LOG_ERROR("kvu iter record invalid, devKeyLen:" << devKeyLen << ".");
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
        int grc = ctx->dev.ops->getMeta(ctx->dev.dev, ctx->dev.ks, devKey, devKeyLen, &size, &mtime);
        if (grc != BIO_OK) {
            LOG_WARN("kvu list stat failed, ret:" << grc << ", devKeyLen:" << devKeyLen << ".");
            continue; /* 对齐 Ceph：坏对象跳过不中断枚举 */
        }

        /* 回调（返回非 0 立即终止，配合调用方 1000 条封顶） */
        int stop = cb(user, reinterpret_cast<const char *>(devKey), size, mtime);
        if (stop != 0) {
            break;
        }
    }
    ctx->dev.ops->free(rec);
    ctx->dev.ops->iterDestroy(ctx->dev.dev, iter);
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

    auto *ctx = new (std::nothrow) kvu_ctx_t();
    if (ctx == nullptr) {
        return BIO_ALLOC_FAIL;
    }
    /* key 上限固定 KVU_USER_KEY_MAX（255 = SNIA 设备 key 硬上限） */
    ctx->userMaxKeyLen = KVU_USER_KEY_MAX;

    /* 设备打开（编译期选择真实驱动 / UT 内存设备） */
    BResult ret;
#ifdef DEBUG_UT
    ret = KvuDevOpenMock(&params, &ctx->dev);
#else
    ret = KvuDevOpenReal(&params, &ctx->dev);
#endif
    if (ret != BIO_OK) {
        delete ctx;
        return ret;
    }

    /* 设备能力下限校验：key 上限不满足直接拒绝启动。
     * value 上限不设启动门槛——超限对象由 store 报设备错误 */
    if (ctx->dev.maxKeyLen < KVU_USER_KEY_MAX) {
        LOG_ERROR("kvu_init device capability too low, maxKeyLen:" << ctx->dev.maxKeyLen << ".");
        kvu_stop(ctx);
        return BIO_UFS_IOERR;
    }

    *outCtx = ctx;
    LOG_INFO("kvu init succeed, maxValLen:" << ctx->dev.maxValLen << ", device:" << p->device << ".");
    return BIO_OK;
}

void kvu_stop(kvu_ctx_t *ctx)
{
    if (ctx == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(ctx->lock);
#ifdef DEBUG_UT
        KvuDevCloseMock(&ctx->dev);
#else
        KvuDevCloseReal(&ctx->dev);
#endif
    }
    delete ctx;
}
} // namespace kvu
} // namespace bio
} // namespace ock
