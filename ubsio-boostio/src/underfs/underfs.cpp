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

#include "underfs.h"

using namespace ock::bio;

int32_t UfsInit()
{
    UnderFsPtr underFsPtr = UnderFs::Instance();
    if (underFsPtr == nullptr) {
        LOG_ERROR("Create underfs instance fail.");
        return BIO_ERR;
    }
    return underFsPtr->Init();
}

void UfsStop()
{
    UnderFs::Instance()->Stop();
}

int32_t UfsPut(const char *key, const char *value, const size_t len)
{
    return UnderFs::Instance()->Put(key, value, len);
}

int32_t UfsGet(const char *key, char *value, const size_t len, const uint64_t off)
{
    return UnderFs::Instance()->Get(key, value, len, off);
}

int32_t UfsDelete(const char *key)
{
    return UnderFs::Instance()->Delete(key);
}

int32_t UfsStat(const char *key, ObjStatInfo *objStat)
{
    FileSystem::ObjStat statInfo;
    auto ret = UnderFs::Instance()->Stat(key, statInfo);
    if (LIKELY(ret == BIO_OK)) {
        objStat->size = statInfo.size;
        objStat->time = statInfo.time;
    }
    return ret;
}

int32_t UfsList(const char *prefix, ObjStatInfo **objStat, int *objNum)
{
    std::unordered_map<std::string, FileSystem::ObjStat> listObjs;
    auto ret = UnderFs::Instance()->List(prefix, listObjs);
    if (UNLIKELY(ret != BIO_OK)) {
        return ret;
    }
    *objStat = (ObjStatInfo *)malloc(sizeof(ObjStatInfo) * (listObjs.size()));
    if (*objStat == nullptr) {
        return BIO_UFS_IOERR;
    }
    uint32_t index = 0;
    for (auto &obj : listObjs) {
        CopyKey((*objStat)[index].key, obj.first.c_str(), MAX_KEY_SIZE);
        (*objStat)[index].size = obj.second.size;
        (*objStat)[index].time = obj.second.time;
        index++;
    }
    *objNum = index;
    return ret;
}

void UfsInitUnderFsConfig(UnderFsConfigInfo config)
{
    BioConfig::UnderFsConfig bioConfig;
    /* C ABI 边界：宿主传入的 const char* 可能为空，nullptr 赋 std::string 属 UB，统一判空 */
    bioConfig.underFsType = config.underFsType != nullptr ? config.underFsType : "";
    bioConfig.cephConfig.cfgPath = config.cephConfig.cfgPath != nullptr ? config.cephConfig.cfgPath : "";
    bioConfig.cephConfig.cluster = config.cephConfig.cluster != nullptr ? config.cephConfig.cluster : "";
    bioConfig.cephConfig.user = config.cephConfig.user != nullptr ? config.cephConfig.user : "";
    bioConfig.cephConfig.pools[0] = config.cephConfig.poolName != nullptr ? config.cephConfig.poolName : "";
    bioConfig.hdfsConfig.nameNode = config.hdfsConfig.nameNode != nullptr ? config.hdfsConfig.nameNode : "";
    bioConfig.hdfsConfig.workingPath =
        config.hdfsConfig.workingPath != nullptr ? config.hdfsConfig.workingPath : "";
    bioConfig.kvuConfig.device = config.kvuConfig.device != nullptr ? config.kvuConfig.device : "";
    bioConfig.kvuConfig.libPath = config.kvuConfig.libPath != nullptr ? config.kvuConfig.libPath : "";
    bioConfig.kvuConfig.keyspace = config.kvuConfig.keyspace != nullptr ? config.kvuConfig.keyspace : "";
    bioConfig.kvuConfig.enable = config.kvuConfig.enable != 0;
    UnderFs::InitUnderFsConfig(bioConfig);
}

/* ---- KV 直连通道（KV 语义模式，设计文档第 3.1 节）----
 * 闸门 = UnderFs::KvDirect()：enable=false 或后端非 kvu 时返回空，
 * 各方法返回 BIO_UFS_KV_UNSUPPORTED，文件语义路径完全不受影响。 */

int32_t UfsKvEnabled()
{
    return UnderFs::KvDirect() != nullptr ? 1 : 0;
}

int32_t UfsKvPut(const char *key, const char *value, const size_t len)
{
    auto kv = UnderFs::KvDirect();
    if (kv == nullptr) {
        LOG_ERROR("KV direct channel is not available, put ignored, key:" << (key != nullptr ? key : "null") << ".");
        return BIO_UFS_KV_UNSUPPORTED;
    }
    return kv->KvPut(key, value, len);
}

int32_t UfsKvGet(const char *key, char *value, const size_t len, const uint64_t off)
{
    auto kv = UnderFs::KvDirect();
    if (kv == nullptr) {
        LOG_ERROR("KV direct channel is not available, get ignored, key:" << (key != nullptr ? key : "null") << ".");
        return BIO_UFS_KV_UNSUPPORTED;
    }
    return kv->KvGet(key, value, len, off);
}

int32_t UfsKvDelete(const char *key)
{
    auto kv = UnderFs::KvDirect();
    if (kv == nullptr) {
        LOG_ERROR("KV direct channel is not available, delete ignored, key:"
            << (key != nullptr ? key : "null") << ".");
        return BIO_UFS_KV_UNSUPPORTED;
    }
    return kv->KvDelete(key);
}

int32_t UfsKvStat(const char *key, uint64_t *size, uint64_t *mtime)
{
    auto kv = UnderFs::KvDirect();
    if (kv == nullptr) {
        LOG_ERROR("KV direct channel is not available, stat ignored, key:"
            << (key != nullptr ? key : "null") << ".");
        return BIO_UFS_KV_UNSUPPORTED;
    }
    return kv->KvStat(key, size, mtime);
}

int32_t UfsKvList(const char *prefix, UfsKvListCb cb, void *user)
{
    auto kv = UnderFs::KvDirect();
    if (kv == nullptr) {
        LOG_ERROR("KV direct channel is not available, list ignored, prefix:"
            << (prefix != nullptr ? prefix : "null") << ".");
        return BIO_UFS_KV_UNSUPPORTED;
    }
    return kv->KvList(prefix, cb, user);
}
