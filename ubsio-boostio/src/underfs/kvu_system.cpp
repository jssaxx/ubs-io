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
/* List 调用方 1000 条封顶（UBSIO 侧事实） */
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
    return ctx->count >= KVU_LIST_CAP ? 1 : 0; /* 满 1000 条提前终止（回调非 0 即停） */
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
    /* size_t→uint32 截断防御：len 超过 uint32 表达域时前置拒绝（错误码与 kvu_put 一致）。
     * 单对象长度不设 UBSIO 侧常量上限：整对象一条 KV 直存，长度是否可容纳由设备上报的
     * max_value_len 裁决（超出时由设备侧拒绝）。 */
    if (len > UINT32_MAX) {
        LOG_ERROR("kvu put len overflow, len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    /* mtime 入参被 kvu 层忽略（写入时刻由虚拟对象存储侧记录）；
     * 保留传参以稳定 kvu_put 签名（UnderFS 契约无 mtime 入参，对齐 Ceph 服务端时间语义） */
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
    /* Stat = 对象元数据查询（kvu_stat，第 17 符号 kvsim_get_kvp_meta）：
     * 返回设备侧记录的真实长度与 mtime，不按长度过滤（大对象可读；与 Ceph/HDFS
     * 的 4 MiB Stat 过滤不同，差异登记于设计文档第 5 节） */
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

/* ---- UfsKvDirect：KV 直连通道（KV 语义模式，设计文档第 3.1 节）----
 * 直调 kvu_* 原生 API：参数校验、上限语义均由 kvu 层原生契约承载（len==0 /
 * 设备 max_value_len / key 长度），此层仅做 ABI 安全防御（size_t→uint32 截断），
 * 无 FileSystem 适配层的语义过滤。 */

namespace {
/* UfsKvListCb（C ABI 回调）到 kvu_list_cb 的桥接 */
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
