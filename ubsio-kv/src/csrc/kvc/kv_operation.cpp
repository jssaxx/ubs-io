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

#include "kv_operation.h"
#include <fcntl.h>
#include <sys/mman.h>
#include <cstring>
#include <memory>
#include <vector>
#include "bio_c.h"
#include "dl_biosdk_api.h"
#include "ubsio_kvc_err.h"
#include "ubsio_kvc_log.h"

namespace ock {
namespace ubsio {

KvOperation *KvOperation::gInstance = nullptr;
std::mutex KvOperation::gLock;
constexpr uint32_t BATCH_LIMIT = 1000;

namespace {
/* KV semantic mode key spec: device key is at least 4 bytes, user key is at most
 * 255 bytes. Reject at the KV entry so a bad key fails at put/get time instead of
 * failing later during eviction. */
constexpr size_t KV_USER_KEY_MIN_LEN = 4;
constexpr size_t KV_USER_KEY_MAX_LEN = 255;

bool KvKeyValid(const std::string &key)
{
    return key.size() >= KV_USER_KEY_MIN_LEN && key.size() <= KV_USER_KEY_MAX_LEN;
}
} // namespace

int32_t KvOperation::Initialize(const std::string &path)
{
    std::lock_guard<std::mutex> guard(mMutex);
    if (mInited) {
        LOG_INFO("Kv operation has been initialized");
        return UBSIO_KVC_OK;
    }
    mInited = true;
    return UBSIO_KVC_OK;
}

void KvOperation::UnInitialize(void)
{
    std::lock_guard<std::mutex> guard(mMutex);
    if (!mInited) {
        LOG_INFO("KvOperation has not been initialized");
        return;
    }
    ExitKvExecutor();
    mInited = false;
}

int32_t KvOperation::KvPutData(const std::string &key, void *value, size_t len)
{
    if (!KvKeyValid(key)) {
        LOG_ERROR("Invalid kv key length:" << key.size() << ", expect 4..255.");
        return UBSIO_KVC_INVALID_PARAM;
    }
    ObjLocation location;
    CResult status =
        DlBioSdkApi::CalcLocation(tenantId, static_cast<uint64_t>(std::hash<std::string>{}(key)), &location);
    if (UNLIKELY(status != CResult::RET_CACHE_OK)) {
        LOG_ERROR("Calc location failed, status:" << status);
        return UBSIO_KVC_ERR;
    }
    return DlBioSdkApi::Put(tenantId, key.c_str(), reinterpret_cast<char *>(value), (uint64_t)len, location);
}

int32_t KvOperation::KvGetData(const std::string &key, void *value, size_t len)
{
    if (!KvKeyValid(key)) {
        LOG_ERROR("Invalid kv key length:" << key.size() << ", expect 4..255.");
        return UBSIO_KVC_INVALID_PARAM;
    }
    ObjLocation location;
    CResult status =
        DlBioSdkApi::CalcLocation(tenantId, static_cast<uint64_t>(std::hash<std::string>{}(key)), &location);
    if (UNLIKELY(status != CResult::RET_CACHE_OK)) {
        LOG_ERROR("CalcLocation failed with returned status " << status);
        return UBSIO_KVC_ERR;
    }
    /* KV 语义：len 是调用方缓冲区容量，必须先与对象真实长度比较，
     * 短缓冲直接报错，禁止静默截断。 */
    ObjStat stat;
    stat.size = 0;
    auto statRet = DlBioSdkApi::Stat(tenantId, key.c_str(), location, &stat);
    if (statRet != CResult::RET_CACHE_OK) {
        return UBSIO_KVC_ERR;
    }
    if (stat.size > len) {
        LOG_ERROR("Get buffer too small, key:" << key << ", need:" << stat.size << ", buf:" << len << ".");
        return UBSIO_KVC_INVALID_PARAM;
    }
    uint64_t outLength = 0;
    return DlBioSdkApi::Get(tenantId, key.c_str(), 0, (uint64_t)len, location, reinterpret_cast<char *>(value),
                            &outLength);
}

int32_t KvOperation::KvDeleteKey(const std::string &key)
{
    if (!KvKeyValid(key)) {
        LOG_ERROR("Invalid kv key length:" << key.size() << ", expect 4..255.");
        return UBSIO_KVC_INVALID_PARAM;
    }
    ObjLocation location;
    CResult status =
        DlBioSdkApi::CalcLocation(tenantId, static_cast<uint64_t>(std::hash<std::string>{}(key)), &location);
    if (UNLIKELY(status != CResult::RET_CACHE_OK)) {
        LOG_ERROR("CalcLocation failed with returned status " << status);
        return UBSIO_KVC_ERR;
    }
    return DlBioSdkApi::Delete(tenantId, key.c_str(), location);
}

bool KvOperation::KvExistKey(const std::string &key)
{
    if (!KvKeyValid(key)) {
        LOG_ERROR("Invalid kv key length:" << key.size() << ", expect 4..255.");
        return false;
    }
    ObjLocation location;
    CResult status =
        DlBioSdkApi::CalcLocation(tenantId, static_cast<uint64_t>(std::hash<std::string>{}(key)), &location);
    if (UNLIKELY(status != CResult::RET_CACHE_OK)) {
        LOG_ERROR("CalcLocation failed with returned status " << status);
        return false;
    }
    ObjStat stat;
    stat.size = 0;
    auto ret = DlBioSdkApi::Stat(tenantId, key.c_str(), location, &stat);
    if ((ret != CResult::RET_CACHE_OK) || (stat.size == 0)) {
        return false;
    }
    return true;
}

int32_t KvOperation::KvGetLengthKey(const std::string &key, uint32_t &length)
{
    if (!KvKeyValid(key)) {
        LOG_ERROR("Invalid kv key length:" << key.size() << ", expect 4..255.");
        return UBSIO_KVC_INVALID_PARAM;
    }
    ObjLocation location;
    CResult status =
        DlBioSdkApi::CalcLocation(tenantId, static_cast<uint64_t>(std::hash<std::string>{}(key)), &location);
    if (UNLIKELY(status != CResult::RET_CACHE_OK)) {
        LOG_ERROR("CalcLocation failed with returned status " << status);
        return UBSIO_KVC_ERR;
    }
    ObjStat stat;
    stat.size = 0;
    auto ret = DlBioSdkApi::Stat(tenantId, key.c_str(), location, &stat);
    if ((ret != CResult::RET_CACHE_OK) || (stat.size == 0)) {
        LOG_ERROR("Exist data from meta failed, ret: " << ret);
        return UBSIO_KVC_ERR;
    }
    length = stat.size;
    return UBSIO_KVC_OK;
}

int32_t KvOperation::BatchKvGetData(const std::vector<std::string> &key, void **bufs, std::vector<size_t> &lengths,
                                    std::vector<int> &results)
{
    uint32_t keysCount = key.size();
    std::vector<ObjLocation> locationVec(keysCount);
    std::vector<uint64_t> realLength(keysCount);
    std::vector<uint64_t> offsets(keysCount, 0);
    std::vector<const char *> keys(keysCount);
    for (size_t i = 0; i < keysCount; i++) {
        ObjLocation location;
        CResult status =
            DlBioSdkApi::CalcLocation(tenantId, static_cast<uint64_t>(std::hash<std::string>{}(key[i])), &location);
        if (UNLIKELY(status != CResult::RET_CACHE_OK)) {
            LOG_ERROR("Calc location failed, status:" << status);
            return UBSIO_KVC_ERR;
        }
        locationVec[i] = location;
        keys[i] = key[i].c_str();
    }

    /* KV 语义：先按对象真实长度校验缓冲区，短缓冲逐项报错（不静默截断）。
     * 合规项压缩后批量下发，避免为个别短缓冲拖垮整批。 */
    std::vector<uint32_t> good;
    good.reserve(keysCount);
    for (size_t i = 0; i < keysCount; ++i) {
        if (!KvKeyValid(key[i])) {
            LOG_ERROR("Invalid kv key length:" << key[i].size() << ", expect 4..255, index:" << i << ".");
            results[i] = UBSIO_KVC_INVALID_PARAM;
            continue;
        }
        ObjStat stat;
        stat.size = 0;
        auto st = DlBioSdkApi::Stat(tenantId, keys[i], locationVec[i], &stat);
        if (st == CResult::RET_CACHE_OK && stat.size > lengths[i]) {
            LOG_ERROR("Buffer too small, key:" << key[i] << ", need:" << stat.size << ", buf:" << lengths[i] << ".");
            results[i] = UBSIO_KVC_INVALID_PARAM;
            continue;
        }
        good.push_back(static_cast<uint32_t>(i));
    }
    if (good.empty()) {
        return UBSIO_KVC_OK;
    }
    if (good.size() == keysCount) {
        BatchGetContext ctx{tenantId,           keys.data(), keysCount,         offsets.data(), lengths.data(),
                            locationVec.data(), bufs,        realLength.data(), results.data()};
        return mBatchGetStrategy->Execute(ctx);
    }

    std::vector<const char *> goodKeys(good.size());
    std::vector<uint64_t> goodOffsets(good.size(), 0);
    std::vector<uint64_t> goodLengths(good.size());
    std::vector<ObjLocation> goodLocations(good.size());
    std::vector<void *> goodBufs(good.size());
    std::vector<uint64_t> goodReal(good.size(), 0);
    std::vector<int32_t> goodResults(good.size(), UBSIO_KVC_ERR);
    for (size_t j = 0; j < good.size(); ++j) {
        uint32_t index = good[j];
        goodKeys[j] = keys[index];
        goodLengths[j] = lengths[index];
        goodLocations[j] = locationVec[index];
        goodBufs[j] = bufs[index];
    }
    BatchGetContext goodCtx{tenantId,           goodKeys.data(),    static_cast<uint32_t>(good.size()),
                            goodOffsets.data(), goodLengths.data(), goodLocations.data(),
                            goodBufs.data(),    goodReal.data(),    goodResults.data()};
    int32_t ret = mBatchGetStrategy->Execute(goodCtx);
    for (size_t j = 0; j < good.size(); ++j) {
        results[good[j]] = goodResults[j];
    }
    return ret;
}

int32_t KvOperation::BatchKvExistKey(const std::vector<std::string> &key, bool *results)
{
    uint32_t keysCount = key.size();
    for (size_t i = 0; i < keysCount; ++i) {
        if (!KvKeyValid(key[i])) {
            LOG_ERROR("Invalid kv key length:" << key[i].size() << ", expect 4..255, index:" << i << ".");
            return UBSIO_KVC_INVALID_PARAM;
        }
    }
    std::vector<ObjLocation> locationVec(keysCount);
    std::vector<const char *> keys(keysCount);
    for (size_t i = 0; i < keysCount; i++) {
        ObjLocation location;
        CResult status =
            DlBioSdkApi::CalcLocation(tenantId, static_cast<uint64_t>(std::hash<std::string>{}(key[i])), &location);
        if (UNLIKELY(status != CResult::RET_CACHE_OK)) {
            LOG_ERROR("Calc location failed, status:" << status);
            return UBSIO_KVC_ERR;
        }
        locationVec[i] = location;
        keys[i] = key[i].c_str();
    }

    int ret = DlBioSdkApi::BatchExist(tenantId, keys.data(), locationVec.data(), keysCount, results);
    if (ret != UBSIO_KVC_OK) {
        LOG_ERROR("BioBatchExist failed with returned status " << ret);
        return UBSIO_KVC_ERR;
    }
    return UBSIO_KVC_OK;
}

int32_t KvOperation::BatchKvPutData(const std::vector<std::string> &key, std::vector<void *> &value,
                                    std::vector<size_t> &lengths, std::vector<int> &results)
{
    auto totalSize = key.size();
    for (uint32_t start = 0; start < totalSize; start += BATCH_LIMIT) {
        sem_t sem;
        sem_init(&sem, 0, 0);
        uint32_t end = std::min(start + BATCH_LIMIT, (uint32_t)totalSize);
        uint32_t batchSize = end - start;
        auto keySize = std::make_shared<std::atomic<uint32_t>>(batchSize);
        for (uint32_t i = start; i < end; i++) {
            auto index = i;
            auto keyCopy = key[i];
            auto valueCopy = value[i];
            auto lengthCopy = lengths[i];
            std::function<void()> func = [this, index, keyCopy, valueCopy, lengthCopy, &results, keySize, &sem,
                                          totalSize]() {
                auto ret = KvPutData(keyCopy, valueCopy, lengthCopy);
                if (ret != UBSIO_KVC_OK) {
                    LOG_ERROR("Batch put data failed, ret: " << ret << " batch num: " << totalSize << " i:" << index);
                }
                results[index] = ret;
                if (keySize->fetch_sub(1) == 1) {
                    sem_post(&sem);
                }
            };

            auto result = mKvExecutor->Execute(func);
            if (!result) {
                LOG_ERROR("Execute batch put data, batch num: " << totalSize << " i:" << i);
                sem_destroy(&sem);
                return UBSIO_KVC_ERR;
            }
        }
        sem_wait(&sem);
        sem_destroy(&sem);
    }
    return UBSIO_KVC_OK;
}

int32_t KvOperation::BatchKvDeleteKey(const std::vector<std::string> &key, std::vector<int> &results)
{
    auto totalSize = key.size();
    for (uint32_t start = 0; start < totalSize; start += BATCH_LIMIT) {
        sem_t sem;
        sem_init(&sem, 0, 0);
        uint32_t end = std::min(start + BATCH_LIMIT, (uint32_t)totalSize);
        uint32_t batchSize = end - start;
        auto keySize = std::make_shared<std::atomic<uint32_t>>(batchSize);
        for (uint32_t i = start; i < end; i++) {
            auto index = i;
            auto keyCopy = key[i];
            std::function<void()> func = [this, index, keyCopy, &results, keySize, &sem, totalSize]() {
                auto ret = KvDeleteKey(keyCopy);
                if (ret != UBSIO_KVC_OK) {
                    LOG_ERROR("Batch delete key failed, ret: " << ret << " batch num: " << totalSize << " i:" << index);
                }
                results[index] = ret;
                if (keySize->fetch_sub(1) == 1) {
                    sem_post(&sem);
                }
            };

            auto result = mKvExecutor->Execute(func);
            if (!result) {
                LOG_ERROR("Execute batch delete key, batch num: " << totalSize << " i:" << i);
                sem_destroy(&sem);
                return UBSIO_KVC_ERR;
            }
        }
        sem_wait(&sem);
        sem_destroy(&sem);
    }
    return UBSIO_KVC_OK;
}

int32_t KvOperation::BatchGetLengthKey(const std::vector<std::string> &key, std::vector<uint32_t> &lengths,
                                       std::vector<int> &results)
{
    auto totalSize = key.size();
    for (uint32_t start = 0; start < totalSize; start += BATCH_LIMIT) {
        sem_t sem;
        sem_init(&sem, 0, 0);
        uint32_t end = std::min(start + BATCH_LIMIT, (uint32_t)totalSize);
        uint32_t batchSize = end - start;
        auto keySize = std::make_shared<std::atomic<uint32_t>>(batchSize);
        for (uint32_t i = start; i < end; i++) {
            auto index = i;
            auto keyCopy = key[i];
            std::function<void()> func = [this, index, keyCopy, &lengths, &results, keySize, &sem, totalSize]() {
                auto ret = KvGetLengthKey(keyCopy, lengths[index]);
                if (ret != UBSIO_KVC_OK) {
                    LOG_ERROR("Batch get length failed, ret: " << ret << " batch num: " << totalSize << " i:" << index);
                }
                results[index] = ret;
                if (keySize->fetch_sub(1) == 1) {
                    sem_post(&sem);
                }
            };

            auto result = mKvExecutor->Execute(func);
            if (!result) {
                LOG_ERROR("Execute batch get length, batch num: " << totalSize << " i:" << i);
                sem_destroy(&sem);
                return UBSIO_KVC_ERR;
            }
        }
        sem_wait(&sem);
        sem_destroy(&sem);
    }
    return UBSIO_KVC_OK;
}
}; // namespace ubsio
} // namespace ock
