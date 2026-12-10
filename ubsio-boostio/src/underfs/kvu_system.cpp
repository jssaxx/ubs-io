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
    /* size_t→uint32 截断先于 kvu_put 的上限校验：len 超过 uint32 表达域时
     * 截断值可能落入合法区间，此处前置拒绝（错误码与 kvu_put 一致） */
    if (len > IO_MAX_LEN) {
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
    /* Stat = 对象元数据查询（kvu_stat，第 17 符号 kvsim_get_kvp_meta），
     * 大于 4 MiB 判 BIO_NOT_EXISTS（对齐 Ceph 后端） */
    uint64_t size = 0;
    uint64_t mtime = 0;
    int ret = kvu::kvu_stat(mCtx, key, &size, &mtime);
    if (ret != BIO_OK) {
        return ret;
    }
    if (size > IO_MAX_LEN) {
        return BIO_NOT_EXISTS;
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
} // namespace bio
} // namespace ock
