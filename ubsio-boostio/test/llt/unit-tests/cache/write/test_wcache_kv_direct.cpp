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

#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

/* 用例要替换 UfsHelper 的后端函数指针并调用 WCache 的私有淘汰入口。
 * 这两个头文件的依赖先于宏包含，访问限制只在 本文件 内对这两个头文件放开。 */
#include "bio_execution.h"
#include "bio_ref.h"
#include "cache_def.h"
#include "cache_slice.h"
#include "cache_slice_operator.h"
#include "flow.h"
#include "wcache_tier.h"
#include "rcache_manager.h"
#include "cm.h"
#define private public
#include "ufs_helper.h"
#include "wcache.h"
#undef private

#include "bio_server.h"
#include "bio_server_c.h"
#include "bio_config_instance.h"
#include "cache.h"
#include "wcache_manager.h"
#include "bdm_core.h"
#include "flow_manager.h"

using namespace ock::bio;

static WCacheManagerPtr gKvWCacheManager = WCacheManager::Instance();

class TestWCacheKvDirect : public testing::Test {
};

namespace {
constexpr uint16_t G_KV_PT_ID = 0;
constexpr uint64_t G_KV_PT_V = 1;
constexpr uint64_t G_KV_VALUE_LEN = NO_1024;

class DaemonConfigGuard {
public:
    DaemonConfigGuard()
    {
        auto &config = const_cast<BioConfig::DaemonConfig &>(BioConfig::Instance()->GetDaemonConfig());
        mConfig = &config;
        mOrigin = config;
    }

    ~DaemonConfigGuard()
    {
        *mConfig = mOrigin;
    }

    BioConfig::DaemonConfig &Get()
    {
        return *mConfig;
    }

private:
    BioConfig::DaemonConfig *mConfig{ nullptr };
    BioConfig::DaemonConfig mOrigin;
};

std::mutex gUfsMutex;
std::set<std::string> gUfsPutKeys;
std::set<std::string> gUfsBackendKeys;
uint64_t gUfsStatCount = 0;
uint64_t gUfsGetCount = 0;

void ResetUfsState()
{
    std::lock_guard<std::mutex> lock(gUfsMutex);
    gUfsPutKeys.clear();
    gUfsBackendKeys.clear();
    gUfsStatCount = 0;
    gUfsGetCount = 0;
}

int UfsKvEnabledStub()
{
    return 1;
}

int UfsKvDisabledStub()
{
    return 0;
}

int UfsPutStub(const char *key, const char *value, size_t len)
{
    (void)value;
    (void)len;
    std::lock_guard<std::mutex> lock(gUfsMutex);
    if (key != nullptr) {
        gUfsPutKeys.emplace(key);
    }
    return BIO_OK;
}

int32_t UfsStatStub(const char *key, ObjStatInfo *objStat)
{
    std::lock_guard<std::mutex> lock(gUfsMutex);
    ++gUfsStatCount;
    bool exists = key != nullptr && gUfsBackendKeys.count(key) > 0;
    if (objStat != nullptr) {
        objStat->size = exists ? static_cast<uint32_t>(G_KV_VALUE_LEN) : 0;
        objStat->time = 0;
    }
    return exists ? BIO_OK : BIO_NOT_EXISTS;
}

int UfsGetStub(const char *key, char *value, size_t len, uint64_t off)
{
    std::lock_guard<std::mutex> lock(gUfsMutex);
    ++gUfsGetCount;
    if (key == nullptr || gUfsBackendKeys.count(key) == 0) {
        return BIO_NOT_EXISTS;
    }
    for (size_t i = 0; i < len; ++i) {
        value[i] = static_cast<char>('A' + (off + i) % 26);
    }
    return BIO_OK;
}

int UfsDeleteStub(const char *key)
{
    (void)key;
    return BIO_OK;
}

/* 构造时把后端函数指针换成上面的桩，析构时还原，不影响其他用例。 */
class UfsOpGuard {
public:
    UfsOpGuard()
    {
        ResetUfsState();
        mUfs = UfsHelper::Instance().Get();
        mKvEnabledOp = mUfs->kvEnabledOp;
        mPutOp = mUfs->putOp;
        mGetOp = mUfs->getOp;
        mDeleteOp = mUfs->deleteOp;
        mStatOp = mUfs->statOp;
        mUfs->kvEnabledOp = UfsKvEnabledStub;
        mUfs->putOp = UfsPutStub;
        mUfs->getOp = UfsGetStub;
        mUfs->deleteOp = UfsDeleteStub;
        mUfs->statOp = UfsStatStub;
    }

    ~UfsOpGuard()
    {
        mUfs->kvEnabledOp = mKvEnabledOp;
        mUfs->putOp = mPutOp;
        mUfs->getOp = mGetOp;
        mUfs->deleteOp = mDeleteOp;
        mUfs->statOp = mStatOp;
        ResetUfsState();
    }

    void SetKvDirectEnabled(bool enabled)
    {
        mUfs->kvEnabledOp = enabled ? UfsKvEnabledStub : UfsKvDisabledStub;
    }

    void PutOnBackend(const Key &key)
    {
        std::lock_guard<std::mutex> lock(gUfsMutex);
        gUfsBackendKeys.emplace(key);
    }

    UfsOpGuard(const UfsOpGuard &) = delete;
    UfsOpGuard &operator=(const UfsOpGuard &) = delete;

private:
    UfsHelper *mUfs{ nullptr };
    decltype(&UfsKvEnabledStub) mKvEnabledOp{ nullptr };
    decltype(&UfsPutStub) mPutOp{ nullptr };
    decltype(&UfsGetStub) mGetOp{ nullptr };
    decltype(&UfsDeleteStub) mDeleteOp{ nullptr };
    decltype(&UfsStatStub) mStatOp{ nullptr };
};

static auto gKvSliceReader = [](const SlicePtr &from, const SlicePtr &to) -> BResult {
    CacheSliceOperator sliceOperator;
    return sliceOperator.Copy(from, to);
};

static auto gKvSliceWriter = [](const SlicePtr &from, const SlicePtr &to) -> BResult {
    CacheSliceOperator sliceOperator;
    return sliceOperator.Copy(from, to);
};

/* 无盘配置下新建一条独立的写缓存流，配置由调用方的 DaemonConfigGuard 保持。 */
BResult CreateNoDiskFlow(uint64_t &flowId)
{
    flowId = 0;
    auto ret = gKvWCacheManager->AllocateFlowId(G_KV_PT_ID, G_KV_PT_V, flowId);
    if (ret != BIO_OK) {
        return ret;
    }
    if (flowId == 0) {
        return BIO_INNER_ERR;
    }
    return gKvWCacheManager->CreateWCache(0, flowId, G_KV_PT_ID, G_KV_PT_V, 0, false);
}

void SetNoDiskConfig(DaemonConfigGuard &configGuard)
{
    auto &config = configGuard.Get();
    config.hasDiskCache = false;
    config.memCap = NO_MAX_VALUE64 / NO_10;
    config.memReadRatio = NO_5;
    config.memWriteRatio = NO_5;
    config.wcacheMemEvictLevel = NO_100;
    config.diskCaps.clear();
}

BResult PutToFlow(uint64_t flowId, uint64_t flowOffset, uint64_t flowIndex, const Key &key)
{
    SliceKey sliceKey(flowId, flowOffset, FLOW_MEMORY, G_KV_VALUE_LEN, flowIndex);
    WCacheSlicePtr slice = nullptr;
    auto ret = gKvWCacheManager->GetWCacheSlice(sliceKey, slice);
    if (ret != BIO_OK) {
        return ret;
    }
    if (slice == nullptr) {
        return BIO_INNER_ERR;
    }
    CacheAttr attr = { 0, LOCAL_AFFINITY, WRITE_BACK };
    return gKvWCacheManager->Put(key, slice, gKvSliceReader, attr, false);
}
} // namespace

/* 无盘淘汰写 kvu 时，已删除的键不得重新写入后端，未删除的键正常写入。 */
TEST_F(TestWCacheKvDirect, test_evict_mem_to_kvu_skips_deleted_slice)
{
    LOG_INFO("test_evict_mem_to_kvu_skips_deleted_slice");
    DaemonConfigGuard configGuard;
    SetNoDiskConfig(configGuard);
    UfsOpGuard ufsGuard;

    uint64_t flowId = 0;
    ASSERT_EQ(CreateNoDiskFlow(flowId), BIO_OK);

    Key deletedKey = "test_evict_mem_to_kvu_deleted";
    Key keptKey = "test_evict_mem_to_kvu_kept";
    ASSERT_EQ(PutToFlow(flowId, 0, 0, deletedKey), BIO_OK);
    ASSERT_EQ(PutToFlow(flowId, G_KV_VALUE_LEN, 1, keptKey), BIO_OK);
    ASSERT_EQ(Cache::Instance().Delete(G_KV_PT_ID, deletedKey), BIO_OK);
    EXPECT_FALSE(gKvWCacheManager->Exist(G_KV_PT_ID, deletedKey));
    EXPECT_TRUE(gKvWCacheManager->Exist(G_KV_PT_ID, keptKey));

    WCachePtr wcache = gKvWCacheManager->GetWCache(flowId);
    ASSERT_NE(wcache, nullptr);
    wcache->mUfsEnable = true;
    ASSERT_EQ(wcache->FlushMem(), BIO_OK);

    std::lock_guard<std::mutex> lock(gUfsMutex);
    EXPECT_EQ(gUfsPutKeys.count(deletedKey), 0U);
    EXPECT_EQ(gUfsPutKeys.count(keptKey), 1U);
}

/* 无盘且 KV 直连时，写缓存未命中的 exist 继续查后端；回源结果不计入写缓存命中。 */
TEST_F(TestWCacheKvDirect, test_exist_without_disk_in_kv_direct_queries_underfs_on_miss)
{
    LOG_INFO("test_exist_without_disk_in_kv_direct_queries_underfs_on_miss");
    DaemonConfigGuard configGuard;
    configGuard.Get().hasDiskCache = false;
    UfsOpGuard ufsGuard;

    uint64_t flowId = 0;
    ASSERT_EQ(CreateNoDiskFlow(flowId), BIO_OK);
    Key cachedKey = "test_exist_kv_direct_cached";
    Key backendKey = "test_exist_kv_direct_on_backend";
    Key missingKey = "test_exist_kv_direct_missing";
    ASSERT_EQ(PutToFlow(flowId, 0, 0, cachedKey), BIO_OK);
    ufsGuard.PutOnBackend(backendKey);

    auto &cache = Cache::Instance();
    auto &stat = WCacheStatistic::Instance();
    uint64_t totalBefore = stat.GetExistTotalCount();
    uint64_t hitBefore = stat.GetExistHitCount();

    EXPECT_TRUE(cache.Exist(G_KV_PT_ID, cachedKey));
    EXPECT_EQ(gUfsStatCount, 0U);

    EXPECT_TRUE(cache.Exist(G_KV_PT_ID, backendKey));
    EXPECT_FALSE(cache.Exist(G_KV_PT_ID, missingKey));
    EXPECT_EQ(gUfsStatCount, 2U);
    EXPECT_EQ(stat.GetExistTotalCount() - totalBefore, 3U);
    EXPECT_EQ(stat.GetExistHitCount() - hitBefore, 1U);
}

/* 有本地盘或未开启 KV 直连时，exist 仍只查写缓存，不访问后端。 */
TEST_F(TestWCacheKvDirect, test_exist_with_disk_or_without_kv_direct_keeps_write_cache_only)
{
    LOG_INFO("test_exist_with_disk_or_without_kv_direct_keeps_write_cache_only");
    UfsOpGuard ufsGuard;
    Key backendKey = "test_exist_kv_direct_not_queried";
    ufsGuard.PutOnBackend(backendKey);

    {
        DaemonConfigGuard configGuard;
        configGuard.Get().hasDiskCache = true;
        EXPECT_FALSE(Cache::Instance().Exist(G_KV_PT_ID, backendKey));
    }
    {
        DaemonConfigGuard configGuard;
        configGuard.Get().hasDiskCache = false;
        ufsGuard.SetKvDirectEnabled(false);
        EXPECT_FALSE(Cache::Instance().Exist(G_KV_PT_ID, backendKey));
        ufsGuard.SetKvDirectEnabled(true);
    }
    EXPECT_EQ(gUfsStatCount, 0U);
}

/* 批量读未命中写缓存时回退到单键读路径，从后端读到数据；未命中只计一次写缓存统计。 */
TEST_F(TestWCacheKvDirect, test_wcache_batch_get_miss_falls_back_to_underfs)
{
    LOG_INFO("test_wcache_batch_get_miss_falls_back_to_underfs");
    UfsOpGuard ufsGuard;
    Key backendKey = "test_wcache_batch_get_on_backend";
    ufsGuard.PutOnBackend(backendKey);

    std::vector<char> value(G_KV_VALUE_LEN);
    MrInfo mrInfo = { reinterpret_cast<uint64_t>(value.data()), static_cast<uint32_t>(value.size()) };
    std::vector<FlowAddr> addrs = { FlowAddr(mrInfo) };
    RCacheSlicePtr dest = MakeRef<RCacheSlice>(G_KV_PT_ID, G_KV_VALUE_LEN, addrs);
    ASSERT_NE(dest, nullptr);

    WCacheBatchSliceWriter batchWriter =
        [](const SlicePtr &, const SlicePtr &, WCacheSliceRefPtr &) -> BResult {
            ADD_FAILURE() << "Batch writer must not be called when the write cache misses.";
            return BIO_INNER_ERR;
        };

    auto &stat = WCacheStatistic::Instance();
    uint64_t totalBefore = stat.GetTotalCount();
    uint64_t hitBefore = stat.GetHitCount();
    uint64_t realLen = 0;
    EXPECT_EQ(Cache::Instance().GetWCacheBatch(backendKey, 0, dest, batchWriter, gKvSliceWriter, realLen), BIO_OK);
    EXPECT_EQ(realLen, G_KV_VALUE_LEN);
    EXPECT_EQ(gUfsGetCount, 1U);
    for (size_t i = 0; i < value.size(); ++i) {
        EXPECT_EQ(value[i], static_cast<char>('A' + i % 26)) << "index:" << i;
    }
    EXPECT_EQ(stat.GetTotalCount() - totalBefore, 1U);
    EXPECT_EQ(stat.GetHitCount() - hitBefore, 0U);
}
