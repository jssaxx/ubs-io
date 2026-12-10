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

#ifndef BOOSTIO_UFS_HELPER_H
#define BOOSTIO_UFS_HELPER_H

#include <dlfcn.h>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include "bio_err.h"
#include "underfs_c.h"

namespace ock {
namespace bio {
class UfsHelper;
using UfsHelperPtr = Ref<UfsHelper>;
class UfsHelper {
public:
    struct ObjStat {
        uint64_t size;
        time_t time;
    };

    inline static UfsHelperPtr &Instance()
    {
        static auto instance = MakeRef<UfsHelper>();
        return instance;
    }

    const BioConfig::UnderFsConfig &GetConfig()
    {
        return mConfig;
    }

    BResult Initialize(BioConfig::UnderFsConfig config)
    {
        mConfig = config;
        if (mConfig.underFsType == "none") {
            return BIO_OK;
        }
        const char *soFileName = "libbio_underfs.so";
        handler = dlopen(soFileName, RTLD_NOW);
        if (handler == nullptr) {
            LOG_ERROR("Failed to open library: " << soFileName << " , dlopen error: " << dlerror() << ".");
            return BIO_UFS_IOERR;
        }

        if (InitOperations() != BIO_OK) {
            LOG_ERROR("Failed to init operations.");
            return BIO_UFS_IOERR;
        }
        UnderFsConfigInfo underFsConfigInfo;
        underFsConfigInfo.underFsType = config.underFsType.c_str();
        underFsConfigInfo.cephConfig.cfgPath = config.cephConfig.cfgPath.c_str();
        underFsConfigInfo.cephConfig.cluster = config.cephConfig.cluster.c_str();
        underFsConfigInfo.cephConfig.user = config.cephConfig.user.c_str();
        /* 非 ceph 后端（none/kvu/hdfs）不配置 pool，避免 at(0) 抛异常 */
        underFsConfigInfo.cephConfig.poolName =
            config.cephConfig.pools.empty() ? "" : config.cephConfig.pools.at(0).c_str();
        underFsConfigInfo.hdfsConfig.nameNode = config.hdfsConfig.nameNode.c_str();
        underFsConfigInfo.hdfsConfig.workingPath = config.hdfsConfig.workingPath.c_str();
        underFsConfigInfo.kvuConfig.device = config.kvuConfig.device.c_str();
        underFsConfigInfo.kvuConfig.libPath = config.kvuConfig.libPath.c_str();
        underFsConfigInfo.kvuConfig.keyspace = config.kvuConfig.keyspace.c_str();
        underFsConfigInfo.kvuConfig.enable = config.kvuConfig.enable ? 1 : 0;
        initUnderFsConfigOp(underFsConfigInfo);
        auto ret = initOp();
        if (ret != BIO_OK) {
            LOG_ERROR("Failed to init underfs, ret:" << ret << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper init success");
        return BIO_OK;
    }

    void Stop()
    {
        if (mConfig.underFsType == "none") {
            return;
        }
        stopOp();
    }

    /* ---- KV 直连通道（KV 语义模式，设计文档第 3.1 节）----
     * 经 UfsKv* C ABI 直调 kvu_* 原生 API；通道未开启时各方法返回
     * BIO_UFS_KV_UNSUPPORTED，消费方以 KvEnabled() 探测能力选路径。*/

    bool KvEnabled()
    {
        return kvEnabledOp != nullptr && kvEnabledOp() == 1;
    }

    BResult KvPut(const char *key, const char *value, const size_t len)
    {
        if (kvPutOp == nullptr) {
            return BIO_UFS_KV_UNSUPPORTED;
        }
        auto ret = kvPutOp(key, value, len);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper kv put failed, ret: " << ret << ", key: " << key << ", len: " << len << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper kv put success, key: " << key << ", len: " << len << ".");
        return ret;
    }

    BResult KvGet(const char *key, char *value, const size_t len, const uint64_t off)
    {
        if (kvGetOp == nullptr) {
            return BIO_UFS_KV_UNSUPPORTED;
        }
        auto ret = kvGetOp(key, value, len, off);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper kv get failed, ret: " << ret << ", key: " << key << ", len: " << len << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper kv get success, key: " << key << ", len: " << len << ", offset: " << off << ".");
        return ret;
    }

    BResult KvDelete(const char *key)
    {
        if (kvDeleteOp == nullptr) {
            return BIO_UFS_KV_UNSUPPORTED;
        }
        auto ret = kvDeleteOp(key);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper kv delete failed, ret: " << ret << ", key: " << key << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper kv delete success, key: " << key << ".");
        return ret;
    }

    BResult KvStat(const char *key, uint64_t &size, uint64_t &mtime)
    {
        if (kvStatOp == nullptr) {
            return BIO_UFS_KV_UNSUPPORTED;
        }
        auto ret = kvStatOp(key, &size, &mtime);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper kv stat failed, ret: " << ret << ", key: " << key << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper kv stat success, key: " << key << ".");
        return ret;
    }

    BResult KvList(const char *prefix, UfsKvListCb cb, void *user)
    {
        if (kvListOp == nullptr) {
            return BIO_UFS_KV_UNSUPPORTED;
        }
        auto ret = kvListOp(prefix, cb, user);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper kv list failed, ret: " << ret << ", prefix: " << prefix << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper kv list success, prefix: " << prefix << ".");
        return ret;
    }

    BResult Put(const char *key, const char *value, const size_t len)
    {
        auto ret = putOp(key, value, len);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper put failed, ret: " << ret << ", key: " << key << ", len: " << len << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper put success, key: " << key << ", len: " << len << ".");
        return ret;
    }

    BResult Get(const char *key, char *value, const size_t len, const uint64_t off)
    {
        auto ret = getOp(key, value, len, off);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper get failed, ret" << ret << ", key: " << key << ", len: " << len << ", offset" << off
                                                  << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper get success, key: " << key << ", len: " << len << ", offset" << off << ".");
        return ret;
    }

    BResult Delete(const char *key)
    {
        auto ret = deleteOp(key);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper delete failed, ret" << ret << ", key: " << key << ".");
            return ret;
        }
        LOG_DEBUG("UfsHelper delete success, key: " << key << ".");
        return ret;
    }

    BResult Stat(const char *key, ObjStat &objStat)
    {
        ObjStatInfo statInfo;
        auto ret = statOp(key, &statInfo);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper stat failed, ret: " << ret << ", key: " << key << ".");
            return ret;
        }
        objStat.size = statInfo.size;
        objStat.time = statInfo.time;
        LOG_DEBUG("UfsHelper stat success, key: " << key << ".");
        return ret;
    }

    BResult List(const char *prefix, std::unordered_map<std::string, ObjStat> &objStat)
    {
        ObjStatInfo *listObjs;
        int size = 0;
        auto ret = listOp(prefix, &listObjs, &size);
        if (UNLIKELY(ret != BIO_OK)) {
            LOG_ERROR("UfsHelper list failed, ret" << ret << ", prefix: " << prefix << ".");
            return ret;
        }
        for (int i = 0; i < size; ++i) {
            objStat.emplace(
                std::make_pair<std::string, ObjStat>(listObjs[i].key, {listObjs[i].size, listObjs[i].time}));
        }
        free(listObjs);
        listObjs = nullptr;
        LOG_DEBUG("UfsHelper list success, prefix: " << prefix << ".");
        return BIO_OK;
    }

    DEFINE_REF_COUNT_FUNCTIONS;

private:
    void *LoadFunction(const char *name)
    {
        void *ptr = nullptr;
        ptr = dlsym(handler, name);
        if (ptr == nullptr) {
            LOG_ERROR("Failed to load function " << name << ".");
            return nullptr;
        }
        return ptr;
    }

    BResult InitOperations()
    {
        if ((initOp = reinterpret_cast<InitFuncPtr>(LoadFunction("UfsInit"))) == nullptr) {
            return BIO_INNER_ERR;
        }
        if ((stopOp = reinterpret_cast<StopFuncPtr>(LoadFunction("UfsStop"))) == nullptr) {
            return BIO_INNER_ERR;
        }
        if ((putOp = reinterpret_cast<PutFuncPtr>(LoadFunction("UfsPut"))) == nullptr) {
            return BIO_INNER_ERR;
        }
        if ((getOp = reinterpret_cast<GetFuncPtr>(LoadFunction("UfsGet"))) == nullptr) {
            return BIO_INNER_ERR;
        }
        if ((deleteOp = reinterpret_cast<DeleteFuncPtr>(LoadFunction("UfsDelete"))) == nullptr) {
            return BIO_INNER_ERR;
        }
        if ((statOp = reinterpret_cast<StatFuncPtr>(LoadFunction("UfsStat"))) == nullptr) {
            return BIO_INNER_ERR;
        }
        if ((listOp = reinterpret_cast<ListFuncPtr>(LoadFunction("UfsList"))) == nullptr) {
            return BIO_INNER_ERR;
        }
        if ((initUnderFsConfigOp = reinterpret_cast<InitUnderFsConfigFuncPtr>(LoadFunction("UfsInitUnderFsConfig"))) ==
            nullptr) {
            return BIO_INNER_ERR;
        }
        /* KV 直连通道为可选增强能力：绑定失败（如旧版 underfs so 无符号）仅告警并整体
         * 置空（避免半绑定状态），不影响文件语义路径；KvEnabled() 返回 false（第 3.1 节） */
        kvPutOp = reinterpret_cast<KvPutFuncPtr>(LoadFunction("UfsKvPut"));
        kvGetOp = reinterpret_cast<KvGetFuncPtr>(LoadFunction("UfsKvGet"));
        kvDeleteOp = reinterpret_cast<KvDeleteFuncPtr>(LoadFunction("UfsKvDelete"));
        kvStatOp = reinterpret_cast<KvStatFuncPtr>(LoadFunction("UfsKvStat"));
        kvListOp = reinterpret_cast<KvListFuncPtr>(LoadFunction("UfsKvList"));
        kvEnabledOp = reinterpret_cast<KvEnabledFuncPtr>(LoadFunction("UfsKvEnabled"));
        if (kvPutOp == nullptr || kvGetOp == nullptr || kvDeleteOp == nullptr || kvStatOp == nullptr ||
            kvListOp == nullptr || kvEnabledOp == nullptr) {
            LOG_WARN("KV direct channel operations not available in underfs library, kv direct mode is disabled.");
            kvPutOp = nullptr;
            kvGetOp = nullptr;
            kvDeleteOp = nullptr;
            kvStatOp = nullptr;
            kvListOp = nullptr;
            kvEnabledOp = nullptr;
        }
        return BIO_OK;
    }

    using InitFuncPtr = int (*)();
    using StopFuncPtr = void (*)();
    using PutFuncPtr = int (*)(const char *, const char *, size_t);
    using GetFuncPtr = int (*)(const char *, char *, const size_t, const uint64_t);
    using DeleteFuncPtr = int (*)(const char *);
    using StatFuncPtr = int32_t (*)(const char *, ObjStatInfo *);
    using ListFuncPtr = int (*)(const char *, ObjStatInfo **, int *);
    using InitUnderFsConfigFuncPtr = void (*)(UnderFsConfigInfo);
    using KvPutFuncPtr = int (*)(const char *, const char *, size_t);
    using KvGetFuncPtr = int (*)(const char *, char *, const size_t, const uint64_t);
    using KvDeleteFuncPtr = int (*)(const char *);
    using KvStatFuncPtr = int (*)(const char *, uint64_t *, uint64_t *);
    using KvListFuncPtr = int (*)(const char *, UfsKvListCb, void *);
    using KvEnabledFuncPtr = int (*)();

    void *handler = nullptr;
    InitFuncPtr initOp = nullptr;
    StopFuncPtr stopOp = nullptr;
    PutFuncPtr putOp = nullptr;
    GetFuncPtr getOp = nullptr;
    DeleteFuncPtr deleteOp = nullptr;
    StatFuncPtr statOp = nullptr;
    ListFuncPtr listOp = nullptr;
    InitUnderFsConfigFuncPtr initUnderFsConfigOp = nullptr;
    KvPutFuncPtr kvPutOp = nullptr;
    KvGetFuncPtr kvGetOp = nullptr;
    KvDeleteFuncPtr kvDeleteOp = nullptr;
    KvStatFuncPtr kvStatOp = nullptr;
    KvListFuncPtr kvListOp = nullptr;
    KvEnabledFuncPtr kvEnabledOp = nullptr;

    BioConfig::UnderFsConfig mConfig;

    DEFINE_REF_COUNT_VARIABLE;
};
} // namespace bio
} // namespace ock
#endif // BOOSTIO_UFS_HELPER_H
