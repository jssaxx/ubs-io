/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.

 * ubs-io is licensed under the Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *      http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

#include "kvu_system.h"

#include <cstring>
#include <ctime>

#include "bio_err.h"
#include "bio_log.h"
#include "kvu/kvu_internal.h"
#include "underfs_config.h"

namespace ock {
namespace bio {
namespace {
/* List 结果条数上限 */
constexpr size_t KVU_LIST_CAP = 1000;

struct ListCtx {
    std::unordered_map<std::string, FileSystem::ObjStat> *out{nullptr};
    size_t count{0};
};

int ListCallback(void *user, const char *key, uint64_t size, uint64_t mtime)
{
    auto *ctx = static_cast<ListCtx *>(user);
    ctx->out->emplace(key, FileSystem::ObjStat{size, static_cast<time_t>(mtime)});
    ctx->count++;
    return ctx->count >= KVU_LIST_CAP ? 1 : 0;
}
} // namespace

BResult KvuSystem::Init()
{
    if (mInited) {
        return BIO_OK;
    }

    auto conf = UnderFsConfig::Instance();
    if (conf == nullptr) {
        LOG_ERROR("KvuSystem init failed, underfs config is null.");
        return BIO_UFS_IOERR;
    }
    const BioConfig::KvuConfig &kvu = conf->GetUnderFsConfig().kvuConfig;

    kvu_params_t params;
    params.device = kvu.device.c_str();
    params.libPath = kvu.libPath.empty() ? nullptr : kvu.libPath.c_str();
    params.keyspace = kvu.keyspace.c_str();

    int ret = kvu::kvu_init(&params, &mCtx);
    if (ret != BIO_OK || mCtx == nullptr) {
        LOG_ERROR("KvuSystem init failed, ret:" << ret << ".");
        mCtx = nullptr;
        return BIO_UFS_IOERR;
    }
    mInited = true;
    return BIO_OK;
}

void KvuSystem::Stop()
{
    if (mCtx != nullptr) {
        kvu::kvu_stop(mCtx);
        mCtx = nullptr;
    }
    mInited = false;
}

BResult KvuSystem::Put(const char *key, const char *value, const size_t len)
{
    if (!mInited || key == nullptr || value == nullptr) {
        return BIO_INVALID_PARAM;
    }
    /* 防止 size_t→uint32 截断 */
    if (len > UINT32_MAX) {
        LOG_ERROR("kvu put len overflow, len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    /* mtime 入参由 kvu_put 忽略 */
    return kvu::kvu_put(mCtx, key, value, static_cast<uint32_t>(len),
                        static_cast<uint64_t>(time(nullptr)));
}

BResult KvuSystem::Get(const char *key, char *value, const size_t len, const uint64_t off)
{
    if (!mInited || key == nullptr || value == nullptr) {
        return BIO_INVALID_PARAM;
    }
    if (len > UINT32_MAX) {
        LOG_ERROR("kvu get len overflow, len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    return kvu::kvu_get(mCtx, key, value, static_cast<uint32_t>(len), off);
}

BResult KvuSystem::Delete(const char *key)
{
    if (!mInited || key == nullptr) {
        return BIO_INVALID_PARAM;
    }
    return kvu::kvu_delete(mCtx, key);
}

BResult KvuSystem::Stat(const char *key, ObjStat &objStat)
{
    if (!mInited || key == nullptr) {
        return BIO_INVALID_PARAM;
    }
    /* Stat 不按对象长度过滤（与 Ceph/HDFS 后端的 4 MiB 过滤不同） */
    uint64_t size = 0;
    uint64_t mtime = 0;
    int ret = kvu::kvu_stat(mCtx, key, &size, &mtime);
    if (ret != BIO_OK) {
        return ret;
    }
    objStat.size = size;
    objStat.time = static_cast<time_t>(mtime);
    return BIO_OK;
}

BResult KvuSystem::List(const char *prefix, std::unordered_map<std::string, ObjStat> &objStat)
{
    if (!mInited) {
        return BIO_INVALID_PARAM;
    }
    ListCtx listCtx;
    listCtx.out = &objStat;
    int ret = kvu::kvu_list(mCtx, prefix != nullptr ? prefix : "", ListCallback, &listCtx);
    if (ret != BIO_OK) {
        objStat.clear();
        return ret;
    }
    return BIO_OK;
}

/* ---- UfsKvDirect：KV 直连通道，直接调用 kvu_* 接口 ---- */

namespace {
/* 把 UfsKvListCb 回调桥接到 kvu_list_cb */
struct KvListBridgeCtx {
    UfsKvListCb cb{nullptr};
    void *user{nullptr};
};

int KvListBridgeCb(void *user, const char *key, uint64_t size, uint64_t mtime)
{
    auto *bridge = static_cast<KvListBridgeCtx *>(user);
    return bridge->cb(bridge->user, key, size, mtime);
}
} // namespace

BResult KvuSystem::KvPut(const char *key, const char *value, const size_t len)
{
    if (!mInited || key == nullptr || value == nullptr) {
        return BIO_INVALID_PARAM;
    }
    if (len > UINT32_MAX) {
        LOG_ERROR("kv direct put len overflow, len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    return kvu::kvu_put(mCtx, key, value, static_cast<uint32_t>(len),
                        static_cast<uint64_t>(time(nullptr)));
}

BResult KvuSystem::KvGet(const char *key, char *value, const size_t len, const uint64_t off)
{
    if (!mInited || key == nullptr || value == nullptr) {
        return BIO_INVALID_PARAM;
    }
    if (len > UINT32_MAX) {
        LOG_ERROR("kv direct get len overflow, len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    return kvu::kvu_get(mCtx, key, value, static_cast<uint32_t>(len), off);
}

BResult KvuSystem::KvDelete(const char *key)
{
    if (!mInited || key == nullptr) {
        return BIO_INVALID_PARAM;
    }
    return kvu::kvu_delete(mCtx, key);
}

BResult KvuSystem::KvStat(const char *key, uint64_t *size, uint64_t *mtime)
{
    if (!mInited || key == nullptr || size == nullptr || mtime == nullptr) {
        return BIO_INVALID_PARAM;
    }
    return kvu::kvu_stat(mCtx, key, size, mtime);
}

BResult KvuSystem::KvList(const char *prefix, UfsKvListCb cb, void *user)
{
    if (!mInited || cb == nullptr) {
        return BIO_INVALID_PARAM;
    }
    KvListBridgeCtx bridge;
    bridge.cb = cb;
    bridge.user = user;
    return kvu::kvu_list(mCtx, prefix != nullptr ? prefix : "", KvListBridgeCb, &bridge);
}
} // namespace bio
} // namespace ock
