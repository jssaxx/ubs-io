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

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <new>
#include <string_view>
#include <vector>
#include "ubsio_kvc_log.h"
#include <ubsio_kvc_err.h>
#include "dl_biosdk_api.h"
#include "ubsio_kvc_operation.h"
#include "ubsio_kvc_instance.h"
#include "ubsio_kvc.h"

using namespace ock::ubsio;

namespace {
constexpr int MAX_KEY_LENGTH = 255;
constexpr int MAX_BATCH_OP_COUNT = 16 << 10; // 16K
constexpr int MAX_KV_LAYER_NUM = 2 * 512; // k layer + v layer
constexpr int64_t MAX_KV_LAYER_LENGTH = 2 * 1024 * 1024 * 1024LL; // 2G
constexpr uint64_t DEFAULT_TENANT_ID = 1;

bool IsBatchKeyValid(const char *key)
{
    if (key == nullptr) {
        return false;
    }
    size_t keyLen = strnlen(key, static_cast<size_t>(MAX_KEY_LENGTH) + 1);
    return keyLen > 0 && keyLen <= static_cast<size_t>(MAX_KEY_LENGTH);
}

bool AreBatchStatKeysValid(const char **keys, uint32_t keysCount)
{
    for (uint32_t index = 0; index < keysCount; ++index) {
        if (UNLIKELY(!IsBatchKeyValid(keys[index]))) {
            LOG_ERROR("Invalid batch stat key, index:" << index << ".");
            return false;
        }
    }
    return true;
}

bool IsBatchStatRequestValid(const char **keys, uint32_t keysCount, const UbsioKvBatchStat *stats, uint32_t flags)
{
    if (UNLIKELY(keys == nullptr || stats == nullptr || flags != 0)) {
        LOG_ERROR("Invalid batch stat parameters, keys count:" << keysCount << ", flags:" << flags << ".");
        return false;
    }
    if (UNLIKELY(keysCount == 0 || keysCount > static_cast<uint32_t>(MAX_BATCH_OP_COUNT))) {
        LOG_ERROR("Invalid batch stat keys count:" << keysCount << ".");
        return false;
    }
    return AreBatchStatKeysValid(keys, keysCount);
}

bool PrepareBatchStatLocations(const char **keys, uint32_t keysCount, std::vector<ObjLocation> &locations)
{
    try {
        locations.resize(keysCount);
    } catch (const std::bad_alloc &) {
        LOG_ERROR("Allocate batch stat locations failed, keys count:" << keysCount << ".");
        return false;
    }

    for (uint32_t index = 0; index < keysCount; ++index) {
        auto keyView = std::string_view(keys[index]);
        uint64_t objectId = static_cast<uint64_t>(std::hash<std::string_view>{}(keyView));
        CResult ret = DlBioSdkApi::CalcLocation(DEFAULT_TENANT_ID, objectId, &locations[index]);
        if (UNLIKELY(ret != RET_CACHE_OK)) {
            LOG_ERROR("Calculate batch stat location failed, ret:" << ret << ", index:" << index << ".");
            return false;
        }
    }
    return true;
}
}

UBSIO_API int32_t UbsioKvCacheInit(int32_t devId)
{
    if (UNLIKELY(devId < -1)) {
        LOG_ERROR("Invalid device id: " << devId);
        return UBSIO_KVC_INVALID_PARAM;
    }
    int32_t ret = KvcInstance::Instance().Initialize(devId);
    if (UNLIKELY(ret != UBSIO_KVC_OK)) {
        LOG_ERROR("init kvc instance failed, device id: " << devId << ", ret: " << ret);
        return UBSIO_KVC_ERR;
    }
    return KvcOperationInit(devId);
}

UBSIO_API int32_t UbsioGetUnderFsType(UbsioUnderFsType *type)
{
    if (type == nullptr) {
        return UBSIO_KVC_INVALID_PARAM;
    }
    BioUnderFsType value = BIO_UNDERFS_BUTT;
    if (DlBioSdkApi::GetUnderFsType(&value) != RET_CACHE_OK ||
        static_cast<uint32_t>(value) >= BIO_UNDERFS_BUTT) {
        LOG_ERROR("Query initialized UnderFS type failed.");
        return UBSIO_KVC_ERR;
    }
    *type = static_cast<UbsioUnderFsType>(value);
    return UBSIO_KVC_OK;
}

UBSIO_API int32_t UbsioGetResourceInfo(UbsioResourceInfo *info)
{
    if (UNLIKELY(info == nullptr)) {
        LOG_ERROR("Invalid resource info pointer.");
        return UBSIO_KVC_INVALID_PARAM;
    }
    *info = {};

    int32_t ret = DlBioSdkApi::LoadLibrary();
    if (UNLIKELY(ret != UBSIO_KVC_OK)) {
        LOG_ERROR("Load bio sdk failed, ret:" << ret << ".");
        return UBSIO_KVC_ERR;
    }

    CacheResourcesDesc localResource{};
    CResult bioRet = DlBioSdkApi::ShowLocalCacheResource(&localResource);
    if (UNLIKELY(bioRet != RET_CACHE_OK)) {
        LOG_ERROR("Query local write cache resource failed, ret:" << bioRet << ".");
        return UBSIO_KVC_ERR;
    }

    info->diskCap = localResource.wCacheDiskCapacity;
    info->diskUsed = localResource.wCacheDiskUsedSize;
    info->memCap = localResource.wCacheMemCapacity;
    info->memUsed = localResource.wCacheMemUsedSize;
    info->diskNum = std::min<uint32_t>(localResource.diskNum, UBSIO_RESOURCE_MAX_DISK_NUM);
    for (uint32_t diskIndex = 0; diskIndex < info->diskNum; ++diskIndex) {
        const auto &source = localResource.disks[diskIndex];
        auto &target = info->disks[diskIndex];
        target.status = source.status;
        target.readBandwidth = source.readBandwidth;
        target.writeBandwidth = source.writeBandwidth;
        target.totalBandwidth = source.totalBandwidth;
        target.bandwidthValid = source.bandwidthValid;
        std::snprintf(target.path, sizeof(target.path), "%s", source.path);
        if (target.status != 0) {
            ++info->faultDiskNum;
        }
    }
    return UBSIO_KVC_OK;
}

UBSIO_API int32_t UbsioKvCacheRegisterMetaEventCallback(UbsioMetaEventCallbackC callback, void *context)
{
    int32_t ret = DlBioSdkApi::LoadLibrary();
    if (ret != UBSIO_KVC_OK) {
        LOG_ERROR("load bio sdk failed, ret: " << ret);
        return UBSIO_KVC_ERR;
    }
    return DlBioSdkApi::RegisterMetaEventCallback(callback, context) == RET_CACHE_OK ? UBSIO_KVC_OK : UBSIO_KVC_ERR;
}

UBSIO_API int32_t UbsioKvCacheScanKey(const UbsioKvKeyInfo **items, uint64_t *count, bool *hasMore)
{
    if (UNLIKELY(items == nullptr || count == nullptr || hasMore == nullptr)) {
        LOG_ERROR("Invalid scan key output parameter.");
        return UBSIO_KVC_INVALID_PARAM;
    }
    *items = nullptr;
    *count = 0;
    *hasMore = false;

    int32_t ret = DlBioSdkApi::LoadLibrary();
    if (UNLIKELY(ret != UBSIO_KVC_OK)) {
        LOG_ERROR("Load bio sdk failed, ret:" << ret << ".");
        return UBSIO_KVC_ERR;
    }

    auto bioRet = DlBioSdkApi::ScanKey(1, items, count, hasMore);
    if (UNLIKELY(bioRet != RET_CACHE_OK)) {
        *hasMore = false;
    }
    switch (bioRet) {
        case RET_CACHE_OK:
            return UBSIO_KVC_OK;
        case RET_CACHE_EPERM:
            return UBSIO_KVC_INVALID_PARAM;
        case RET_CACHE_NOT_READY:
        case RET_CACHE_BUSY:
        case RET_CACHE_NEED_RETRY:
            return UBSIO_KVC_EAGAIN;
        case RET_CACHE_NO_SPACE:
            return UBSIO_KVC_ALLOC_FAIL;
        default:
            LOG_ERROR("Scan disk keys failed, ret:" << bioRet << ".");
            return UBSIO_KVC_BIO_ERR;
    }
}

UBSIO_API void UbsioKvCacheFreeScanKeyResult(const UbsioKvKeyInfo **items)
{
    if (items == nullptr || *items == nullptr) {
        return;
    }
    DlBioSdkApi::FreeScanKeyResult(items);
}

UBSIO_API void UbsioKvCacheExit(void) 
{ 
    KvcExit();
}

UBSIO_API int32_t UbsioKvCachePut(const char *key, void *buf, size_t length, uint32_t flags,
    const char *session)
{
    if (UNLIKELY(key == nullptr || buf == nullptr || length == 0)) {
        LOG_ERROR("Invalid parameter, length:" << length);
        return UBSIO_KVC_INVALID_PARAM;
    }
    if (UNLIKELY(strlen(key) > MAX_KEY_LENGTH || strlen(key) < 1)) {
        LOG_ERROR("Invalid parameter");
        return UBSIO_KVC_INVALID_PARAM;
    }
    if (session != nullptr && strnlen(session, UBSIO_KV_SESSION_BUFFER_SIZE) > UBSIO_KV_MAX_SESSION_BYTES) {
        LOG_ERROR("Session exceeds maximum length:" << UBSIO_KV_MAX_SESSION_BYTES << ".");
        return UBSIO_KVC_INVALID_PARAM;
    }
    return KvcPutData(key, buf, length, flags, session);
}

UBSIO_API int32_t UbsioKvCacheBatchPut(const char **keys, 
                                        uint32_t keysCount, 
                                        void **bufs, 
                                        size_t *lengths, 
                                        int *results, 
                                        uint32_t flags,
                                        const char *const *sessions)
 { 
    if (keys == nullptr || bufs == nullptr || lengths == nullptr || results == nullptr) { 
        LOG_ERROR("Invalid params, keysCount: " << keysCount); 
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    if (keysCount > MAX_BATCH_OP_COUNT || keysCount < 1) { 
        LOG_ERROR("Invalid params, keysCount: " << keysCount); 
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    std::vector<std::string> key_vector; 
    std::vector<void *> bufs_vector; 
    std::vector<int> batchResult(keysCount, UBSIO_KVC_ERR); 
    std::vector<size_t> lengths_vector; 
    bufs_vector.reserve(keysCount); 
    key_vector.reserve(keysCount); 
    lengths_vector.reserve(keysCount); 
 
    for (size_t i = 0; i < keysCount; i++) { 
        if (keys[i] == nullptr) { 
            LOG_ERROR("Get invalid key nullptr on idx [" << i << "]"); 
            return UBSIO_KVC_INVALID_PARAM; 
        } 
        if (strlen(keys[i]) > MAX_KEY_LENGTH || strlen(keys[i]) < 1) { 
            LOG_ERROR("Get invalid key length [" << i << "]"); 
            return UBSIO_KVC_INVALID_PARAM; 
        } 
        if (bufs == nullptr || bufs[i] == nullptr || lengths == nullptr || lengths[i] == 0) { 
            LOG_ERROR("Get invalid bufs address [" << i << "]"); 
            return UBSIO_KVC_INVALID_PARAM; 
        } 
        if (sessions != nullptr && sessions[i] != nullptr &&
            strnlen(sessions[i], UBSIO_KV_SESSION_BUFFER_SIZE) > UBSIO_KV_MAX_SESSION_BYTES) {
            LOG_ERROR("Session exceeds maximum length, item:" << i << ".");
            return UBSIO_KVC_INVALID_PARAM;
        }
        key_vector.emplace_back(keys[i]); 
        bufs_vector.emplace_back(bufs[i]); 
        lengths_vector.emplace_back(lengths[i]); 
    } 
 
    auto ret = KvcBatchPutData(key_vector, bufs_vector, lengths_vector, batchResult, flags, sessions);
    if (ret != UBSIO_KVC_OK) { 
        LOG_ERROR("batch put failed, keysCount: " << keysCount); 
        return UBSIO_KVC_ERR; 
    } 
    for (uint32_t i = 0; i < keysCount; ++i) { 
        results[i] = batchResult[i]; 
    } 
    return UBSIO_KVC_OK; 
}

UBSIO_API int32_t UbsioKvCacheGet(const char *key, void *buf, size_t length, uint32_t flags) 
{ 
    if (key == nullptr || buf == nullptr || length == 0) { 
        LOG_ERROR("Invalid params"); 
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    if (strlen(key) > MAX_KEY_LENGTH || strlen(key) < 1) { 
        LOG_ERROR("Invalid params"); 
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    return KvcGetData(key, buf, length, flags); 
}

UBSIO_API bool UbsioKvCacheExist(const char *key, uint32_t flags) 
{ 
    if (key == nullptr || strlen(key) > MAX_KEY_LENGTH || strlen(key) < 1) { 
        LOG_ERROR("Invalid params"); 
        return false; 
    } 
    return KvcExistKey(key, flags); 
}

UBSIO_API int32_t UbsioKvCacheDelete(const char *key, uint32_t flags) 
{ 
    if (key == nullptr || strlen(key) > MAX_KEY_LENGTH || strlen(key) < 1) { 
        LOG_ERROR("Invalid parameter");
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    return KvcDeleteKey(key, flags); 
}

UBSIO_API int32_t UbsioKvCacheBatchDelete(const char **keys, uint32_t keysCount, int32_t *results, uint32_t flags) 
{ 
    if (keys == nullptr || results == nullptr) { 
        LOG_ERROR("Invalid parameter");
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    if (keysCount > MAX_BATCH_OP_COUNT || keysCount < 1) { 
        LOG_ERROR("Invalid parameter");
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    std::vector<std::string> key_vector; 
    std::vector<int> delete_results_vector(keysCount, UBSIO_KVC_ERR); 
    key_vector.reserve(keysCount); 

    for (size_t i = 0; i < keysCount; i++) { 
        if (keys[i] == nullptr) { 
            LOG_ERROR("Get invalid key nullptr on idx [" << i << "]"); 
            return UBSIO_KVC_INVALID_PARAM; 
        } 
        if (strlen(keys[i]) > MAX_KEY_LENGTH || strlen(keys[i]) < 1) { 
            LOG_ERROR("Get invalid key length [" << i << "]"); 
            return UBSIO_KVC_INVALID_PARAM; 
        } 
        key_vector.emplace_back(keys[i]); 
    } 

    auto ret = KvcBatchDeleteKey(key_vector, delete_results_vector, flags); 
    if (ret != UBSIO_KVC_OK) { 
        LOG_ERROR("Kvc batch delete failed"); 
        return UBSIO_KVC_ERR; 
    } 
    for (uint32_t i = 0; i < keysCount; ++i) { 
        results[i] = delete_results_vector[i]; 
    } 
    return UBSIO_KVC_OK; 
}

UBSIO_API int32_t UbsioKvCacheGetLength(const char *key, size_t *length, uint32_t flags) 
{ 
    if (key == nullptr || length == nullptr || strlen(key) > MAX_KEY_LENGTH || strlen(key) < 1) { 
        LOG_ERROR("Invalid params"); 
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    uint32_t size = 0; 
    auto ret = KvcGetKeyLength(key, size, flags); 
    if (ret != UBSIO_KVC_OK) { 
        LOG_ERROR("KvcGetKeyLength failed"); 
        return ret; 
    } 
    *length = static_cast<size_t>(size); 
    return UBSIO_KVC_OK; 
}

UBSIO_API int32_t UbsioKvCacheBatchGetLength(const char **keys, 
                                            uint32_t keysCount, 
                                            size_t *lengths, 
                                            int32_t *results, 
                                            uint32_t flags) 
{ 
    if (keys == nullptr || lengths == nullptr || results == nullptr) { 
        LOG_ERROR("Invalid params, keysCount: " << keysCount); 
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    if (keysCount > MAX_BATCH_OP_COUNT || keysCount < 1) { 
        LOG_ERROR("Invalid params, keysCount: " << keysCount); 
        return UBSIO_KVC_INVALID_PARAM; 
    } 
    std::vector<std::string> key_vector; 
    std::vector<int> length_results_vector(keysCount, UBSIO_KVC_ERR); 
    std::vector<uint32_t> get_lengths; 
    key_vector.reserve(keysCount); 
    get_lengths.reserve(keysCount); 


    for (size_t i = 0; i < keysCount; i++) { 
        if (keys[i] == nullptr) { 
            LOG_ERROR("Get invalid key nullptr on idx [" << i << "]"); 
            return UBSIO_KVC_INVALID_PARAM; 
        } 
        if (strlen(keys[i]) > MAX_KEY_LENGTH || strlen(keys[i]) < 1) { 
            LOG_ERROR("Get invalid key length [" << i << "]"); 
            return UBSIO_KVC_INVALID_PARAM; 
        } 
        key_vector.emplace_back(keys[i]); 
    } 

    auto ret = KvcBatchGetLengthKey(key_vector, get_lengths, length_results_vector, flags); 
    if (ret != UBSIO_KVC_OK) { 
        LOG_ERROR("Kvc batch get length failed"); 
        return UBSIO_KVC_ERR; 
    } 
    for (uint32_t i = 0; i < keysCount; ++i) { 
        lengths[i] = static_cast<size_t>(get_lengths[i]); 
        results[i] = length_results_vector[i]; 
    } 
    return UBSIO_KVC_OK; 
}

UBSIO_API int32_t UbsioKvCacheBatchGet(const char **keys,
                                       uint32_t keysCount,
                                       void **bufs,
                                       size_t *lengths,
                                       int *results,
                                       uint32_t flags)
{
    if (UNLIKELY(keys == nullptr || bufs == nullptr || lengths == nullptr || results == nullptr)) {
        LOG_ERROR("Invalid params, keysCount:" << keysCount << ".");
        return UBSIO_KVC_INVALID_PARAM;
    }
    if (UNLIKELY(keysCount > MAX_BATCH_OP_COUNT || keysCount < 1)) {
        LOG_ERROR("Invalid params, keysCount:" << keysCount << ".");
        return UBSIO_KVC_INVALID_PARAM;
    }

    for (uint32_t i = 0; i < keysCount; ++i) {
        if (UNLIKELY(!IsBatchKeyValid(keys[i]))) {
            LOG_ERROR("Get invalid key, index:" << i << ".");
            return UBSIO_KVC_INVALID_PARAM;
        }
        if (UNLIKELY(lengths[i] == 0)) {
            LOG_ERROR("Get invalid length, index:" << i << ".");
            return UBSIO_KVC_INVALID_PARAM;
        }
    }

    auto ret = KvcBatchGetData(keys, keysCount, bufs, lengths, results, flags);
    if (UNLIKELY(ret != UBSIO_KVC_OK)) {
        LOG_ERROR("Kvc batch get failed, ret:" << ret << ".");
        return UBSIO_KVC_ERR;
    }
    return UBSIO_KVC_OK;
}

UBSIO_API int32_t UbsioKvCacheBatchStat(const char **keys, uint32_t keysCount, UbsioKvBatchStat *stats,
    uint32_t flags, char *const *sessions)
{
    if (UNLIKELY(!IsBatchStatRequestValid(keys, keysCount, stats, flags))) {
        return UBSIO_KVC_INVALID_PARAM;
    }

    if (sessions != nullptr) {
        for (uint32_t index = 0; index < keysCount; ++index) {
            if (sessions[index] == nullptr) {
                LOG_ERROR("Invalid Session output buffer, item:" << index << ".");
                return UBSIO_KVC_INVALID_PARAM;
            }
            sessions[index][0] = '\0';
        }
    }
    static thread_local std::vector<ObjLocation> locations;
    if (UNLIKELY(!PrepareBatchStatLocations(keys, keysCount, locations))) {
        return UBSIO_KVC_BIO_ERR;
    }
    auto ret = DlBioSdkApi::BatchStat(DEFAULT_TENANT_ID, keys, locations.data(), keysCount, stats, sessions);
    if (UNLIKELY(ret != RET_CACHE_OK)) {
        LOG_ERROR("Bio batch stat failed, ret:" << ret << ", keys count:" << keysCount << ".");
        return UBSIO_KVC_BIO_ERR;
    }
    return UBSIO_KVC_OK;
}

int32_t UbsioKvCacheBatchGetDirect(const char **keys,
                                   uint32_t keysCount,
                                   void ***bufs,
                                   size_t **lengths,
                                   uint32_t lengthsRows,
                                   uint32_t lengthsCols,
                                   int *results,
                                   uint32_t flags)
{
    if (UNLIKELY(keys == nullptr || bufs == nullptr || lengths == nullptr || results == nullptr)) {
        LOG_ERROR("Invalid params, keysCount: " << keysCount);
        return UBSIO_KVC_INVALID_PARAM;
    }
    if (UNLIKELY(keysCount > MAX_BATCH_OP_COUNT || keysCount < 1 || lengthsRows != keysCount || lengthsCols > MAX_KV_LAYER_NUM)) {
        LOG_ERROR("Invalid params, keysCount: " << keysCount);
        return UBSIO_KVC_INVALID_PARAM;
    }

    std::vector<std::string> keyVector(keysCount);
    std::vector<int> batchResult(keysCount, UBSIO_KVC_ERR);
    std::vector<std::vector<size_t>> lengthsVector(keysCount);
    std::vector<std::vector<uintptr_t>> npuAddrsVector(keysCount);
    for (uint32_t i = 0; i < keysCount; ++i) {
        if (UNLIKELY(keys[i] == nullptr)) {
            LOG_ERROR("Get invalid key nullptr on idx [" << i << "]");
            return UBSIO_KVC_INVALID_PARAM;
        }
        if (UNLIKELY(strlen(keys[i]) > MAX_KEY_LENGTH || strlen(keys[i]) < 1)) {
            LOG_ERROR("Get invalid key length[" << i << "]");
            return UBSIO_KVC_INVALID_PARAM;
        }
        std::vector<size_t> layerLengths(lengthsCols);
        std::vector<uintptr_t> layerAddrs(lengthsCols);
        for (uint32_t j = 0; j < lengthsCols; ++j) {
            if (UNLIKELY(lengths[i][j] == 0 || lengths[i][j] > MAX_KV_LAYER_LENGTH)) {
                LOG_ERROR("Get invalid lengths[" << i << "][" << j << "], length " << lengths[i][j]);
                return UBSIO_KVC_INVALID_PARAM;
            }
            if (UNLIKELY(bufs[i][j] == nullptr)) {
                LOG_ERROR("Get invalid npuAddrs[" << i << "][" << j << "]");
                return UBSIO_KVC_INVALID_PARAM;
            }
            layerLengths[j] = lengths[i][j];
            layerAddrs[j] = reinterpret_cast<uintptr_t>(bufs[i][j]);
        }
        keyVector[i] = keys[i];
        lengthsVector[i] = layerLengths;
        npuAddrsVector[i] = layerAddrs;
    }

    return KvcInstance::Instance().Read(keyVector, npuAddrsVector, lengthsVector, results);
}

UBSIO_API int32_t UbsioKvCacheBatchExist(const char **keys, uint32_t keysCount, bool *results, uint32_t flags)
{
    if (UNLIKELY(keys == nullptr || results == nullptr)) {
        LOG_ERROR("Invalid params, keysCount: " << keysCount);
        return UBSIO_KVC_INVALID_PARAM;
    }
    if (UNLIKELY(keysCount > MAX_BATCH_OP_COUNT || keysCount < 1)) {
        LOG_ERROR("Invalid params, keysCount: " << keysCount);
        return UBSIO_KVC_INVALID_PARAM;
    }

    std::vector<std::string> keyVector(keysCount);
    for (size_t i = 0; i < keysCount; i++) {
        if (UNLIKELY(keys[i] == nullptr)) {
            LOG_ERROR("Get invalid key nullptr on idx [" << i << "]");
            return UBSIO_KVC_INVALID_PARAM;
        }
        if (UNLIKELY(strlen(keys[i]) > MAX_KEY_LENGTH || strlen(keys[i]) < 1)) {
            LOG_ERROR("Get invalid key length[" << i << "]");
            return UBSIO_KVC_INVALID_PARAM;
        }
        keyVector[i] = keys[i];
    }

    auto ret = KvcBatchExistKey(keyVector, results, flags);
    if (UNLIKELY(ret != UBSIO_KVC_OK)) {
        LOG_ERROR("Kvc batch exist failed, ret:" << ret);
        return UBSIO_KVC_ERR;
    }
    return UBSIO_KVC_OK;
}

UBSIO_API int32_t UbsioKvCacheBatchFree(void **bufs, uint32_t keysCount)
{
    if (UNLIKELY(bufs == nullptr)) {
        LOG_ERROR("Invalid params, keysCount: " << keysCount);
        return UBSIO_KVC_INVALID_PARAM;
    }
    if (UNLIKELY(keysCount > MAX_BATCH_OP_COUNT || keysCount < 1)) {
        LOG_ERROR("Invalid params, keysCount: " << keysCount);
        return UBSIO_KVC_INVALID_PARAM;
    }

    int ret = KvcBatchFreeGetAddress(bufs, keysCount);
    if (UNLIKELY(ret != UBSIO_KVC_OK)) {
        LOG_ERROR("Kvc batch free address failed, ret:" << ret);
        return UBSIO_KVC_ERR;
    }
    return UBSIO_KVC_OK;
}
