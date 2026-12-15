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
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>
#include "gtest/gtest.h"
#include "bio_config_instance.h"
#include "cache_slice.h"
#include "cache_slice_operator.h"

using namespace ock::bio;

namespace {
SlicePtr MakeSlice(std::vector<char> &buffer, const std::vector<std::pair<uint32_t, uint32_t>> &ranges,
    FlowType flowType = FLOW_MEMORY)
{
    std::vector<FlowAddr> addrs;
    uint64_t length = 0;
    for (const auto &range : ranges) {
        addrs.emplace_back(reinterpret_cast<uint64_t>(buffer.data()), range.first, range.second);
        length += range.second;
    }
    return MakeRef<Slice>(length, addrs, flowType);
}

SlicePtr MakeDiskSlice(uint64_t length, uint64_t chunkId = 1)
{
    std::vector<FlowAddr> addrs;
    addrs.emplace_back(chunkId, 0, length);
    return MakeRef<Slice>(length, addrs, FLOW_DISK);
}
}

TEST(TestCacheSliceOperator, CopyMemoryToMemoryAcrossDifferentSegments)
{
    std::vector<char> source{ '0', 'a', 'b', 'c', 'd', 'e', 'f', '9' };
    std::vector<char> target(10, '-');
    auto from = MakeSlice(source, { { 1, 2 }, { 3, 4 } });
    auto to = MakeSlice(target, { { 2, 1 }, { 3, 3 }, { 6, 2 } });

    CacheSliceOperator op;
    ASSERT_EQ(op.Copy(from, to), BIO_OK);
    EXPECT_EQ(std::string(target.data() + 2, 6), "abcdef");
    EXPECT_EQ(target.front(), '-');
    EXPECT_EQ(target.back(), '-');

    EXPECT_EQ(op.Copy(from, from), BIO_OK);
    EXPECT_EQ(op.Copy(SlicePtr(), to), BIO_INVALID_PARAM);
    EXPECT_EQ(op.Copy(from, SlicePtr()), BIO_INVALID_PARAM);

    std::vector<char> shortBuffer(5, 0);
    auto shortSlice = MakeSlice(shortBuffer, { { 0, 5 } });
    EXPECT_EQ(op.Copy(from, shortSlice), BIO_INVALID_PARAM);
}

TEST(TestCacheSliceOperator, CopyCharacterBufferToAndFromSegmentedMemory)
{
    const std::array<char, 7> input{ 'A', 'B', 'C', 'D', 'E', 'F', 'G' };
    std::vector<char> storage(12, '.');
    auto slice = MakeSlice(storage, { { 1, 3 }, { 6, 4 } });
    CacheSliceOperator op;

    ASSERT_EQ(op.Copy(input.data(), slice), BIO_OK);
    EXPECT_EQ(std::string(storage.data() + 1, 3), "ABC");
    EXPECT_EQ(std::string(storage.data() + 6, 4), "DEFG");

    std::array<char, 7> output{};
    ASSERT_EQ(op.Copy(slice, output.data(), output.size()), BIO_OK);
    EXPECT_EQ(output, input);

    EXPECT_EQ(op.Copy(static_cast<const char *>(nullptr), slice), BIO_INVALID_PARAM);
    EXPECT_EQ(op.Copy(input.data(), SlicePtr()), BIO_INVALID_PARAM);
    EXPECT_EQ(op.Copy(slice, static_cast<char *>(nullptr), output.size()), BIO_INVALID_PARAM);
    EXPECT_EQ(op.Copy(slice, output.data(), 0), BIO_INVALID_PARAM);
    EXPECT_NE(op.Copy(slice, output.data(), 3), BIO_OK);
}

TEST(TestCacheSliceOperator, CopyCharacterRangeHandlesBoundaries)
{
    std::vector<char> storage(12, '.');
    auto slice = MakeSlice(storage, { { 0, 3 }, { 4, 4 }, { 9, 3 } });
    CacheSliceOperator op;

    ASSERT_EQ(op.Copy("WXYZ", 2, 4, slice), BIO_OK);
    EXPECT_EQ(storage[2], 'W');
    EXPECT_EQ(std::string(storage.data() + 4, 3), "XYZ");

    auto snapshot = storage;
    EXPECT_EQ(op.Copy("ignored", 1, 0, slice), BIO_OK);
    EXPECT_EQ(storage, snapshot);
    EXPECT_EQ(op.Copy(static_cast<const char *>(nullptr), 0, 1, slice), BIO_INVALID_PARAM);
    EXPECT_EQ(op.Copy("x", 0, 1, MakeDiskSlice(1)), BIO_INVALID_PARAM);
}

TEST(TestCacheSliceOperator, GetPartialSliceSpansAddressBoundaries)
{
    std::vector<char> storage(24, 0);
    auto whole = MakeSlice(storage, { { 1, 4 }, { 8, 5 }, { 16, 3 } });
    CacheSliceOperator op;
    SlicePtr partial;

    ASSERT_EQ(op.GetSliceFromSliceIO(partial, whole, 3, 7), BIO_OK);
    ASSERT_NE(partial, nullptr);
    EXPECT_EQ(partial->GetLength(), 7);
    ASSERT_EQ(partial->GetAddrs().size(), 3);
    EXPECT_EQ(partial->GetAddrs()[0].chunkOffset, 4);
    EXPECT_EQ(partial->GetAddrs()[0].chunkLen, 1);
    EXPECT_EQ(partial->GetAddrs()[1].chunkOffset, 8);
    EXPECT_EQ(partial->GetAddrs()[1].chunkLen, 5);
    EXPECT_EQ(partial->GetAddrs()[2].chunkOffset, 16);
    EXPECT_EQ(partial->GetAddrs()[2].chunkLen, 1);

    ASSERT_EQ(op.GetSliceFromSliceIO(partial, whole, 4, 5), BIO_OK);
    ASSERT_EQ(partial->GetAddrs().size(), 1);
    EXPECT_EQ(partial->GetAddrs()[0].chunkOffset, 8);
    EXPECT_EQ(partial->GetAddrs()[0].chunkLen, 5);
    EXPECT_EQ(op.GetSliceFromSliceIO(partial, SlicePtr(), 0, 1), BIO_INVALID_PARAM);
}

TEST(TestCacheSliceOperator, RejectsUnsupportedDiskCopiesAndDetectsBatchCandidates)
{
    std::vector<char> memory(8, 0);
    auto memorySlice = MakeSlice(memory, { { 0, 8 } });
    auto disk = MakeDiskSlice(8, 11);
    auto otherDisk = MakeDiskSlice(8, 12);
    CacheSliceOperator op;

    EXPECT_EQ(op.Copy(disk, otherDisk), BIO_ERR);
    EXPECT_TRUE(CacheSliceOperator::CanBatchDiskToMemory(disk, memorySlice));
    EXPECT_FALSE(CacheSliceOperator::CanBatchDiskToMemory(memorySlice, disk));
    EXPECT_FALSE(CacheSliceOperator::CanBatchDiskToMemory(disk, otherDisk));
    EXPECT_FALSE(CacheSliceOperator::CanBatchDiskToMemory(SlicePtr(), memorySlice));
    EXPECT_FALSE(CacheSliceOperator::CanBatchDiskToMemory(disk, SlicePtr()));

    std::vector<FlowAddr> sameAddrs;
    sameAddrs.emplace_back(11, 0, 8);
    auto sameAddressMemory = MakeRef<Slice>(8, sameAddrs, FLOW_MEMORY);
    EXPECT_TRUE(CacheSliceOperator::CanBatchDiskToMemory(disk, sameAddressMemory));
}

TEST(TestCacheSlice, SerializeAndDeserializeReadCacheSlice)
{
    std::vector<FlowAddr> addrs;
    addrs.emplace_back(101, 3, 5);
    addrs.emplace_back(202, 7, 9);
    auto original = MakeRef<RCacheSlice>(17, 14, addrs, FLOW_DISK);
    original->SetDataCrc(0x12345678);
    std::vector<char> data(original->GetSerializeLen());
    uint64_t serializedLength = 0;

    EXPECT_EQ(original->Serialize(nullptr, data.size(), serializedLength), BIO_INVALID_PARAM);
    EXPECT_NE(original->Serialize(data.data(), 1, serializedLength), BIO_OK);
    ASSERT_EQ(original->Serialize(data.data(), data.size(), serializedLength), BIO_OK);
    EXPECT_EQ(serializedLength, data.size());

    std::vector<FlowAddr> emptyAddrs;
    auto restored = MakeRef<RCacheSlice>(0, 0, emptyAddrs);
    EXPECT_EQ(restored->Deserialize(nullptr, data.size()), BIO_INVALID_PARAM);
    EXPECT_EQ(restored->Deserialize(data.data(), 1), BIO_INVALID_PARAM);
    ASSERT_EQ(restored->Deserialize(data.data(), data.size()), BIO_OK);
    EXPECT_EQ(restored->GetPtId(), 17);
    EXPECT_EQ(restored->GetLength(), 14);
    EXPECT_EQ(restored->GetFlowType(), FLOW_DISK);
    EXPECT_EQ(restored->GetDataCrc(), 0x12345678U);
    ASSERT_EQ(restored->GetAddrs().size(), 2);
    EXPECT_EQ(restored->GetAddrs()[1].chunkId, 202);
    EXPECT_FALSE(restored->ToString().empty());
}

TEST(TestCacheSlice, SerializeAndDeserializeWriteCacheSlice)
{
    std::vector<FlowAddr> addrs;
    addrs.emplace_back(303, 4, 6);
    WCacheSlice original(21, 22, 23, 6, addrs, FLOW_MEMORY);
    original.SetDataCrc(77);
    std::vector<char> data(original.GetSerializeLen());
    uint64_t serializedLength = 0;

    EXPECT_EQ(original.Serialize(nullptr, data.size(), serializedLength), BIO_INVALID_PARAM);
    EXPECT_NE(original.Serialize(data.data(), sizeof(uint64_t) - 1, serializedLength), BIO_OK);
    EXPECT_NE(original.Serialize(data.data(), sizeof(uint64_t), serializedLength), BIO_OK);
    EXPECT_NE(original.Serialize(data.data(), sizeof(uint64_t) * 2, serializedLength), BIO_OK);
    ASSERT_EQ(original.Serialize(data.data(), data.size(), serializedLength), BIO_OK);

    WCacheSlice restored;
    EXPECT_EQ(restored.Deserialize(nullptr, data.size()), BIO_INVALID_PARAM);
    EXPECT_EQ(restored.Deserialize(data.data(), sizeof(uint64_t) - 1), BIO_INVALID_PARAM);
    EXPECT_EQ(restored.Deserialize(data.data(), sizeof(uint64_t)), BIO_INVALID_PARAM);
    EXPECT_EQ(restored.Deserialize(data.data(), sizeof(uint64_t) * 2), BIO_INVALID_PARAM);
    ASSERT_EQ(restored.Deserialize(data.data(), data.size()), BIO_OK);
    EXPECT_EQ(restored.GetFlowId(), 21);
    EXPECT_EQ(restored.GetOffsetInFlow(), 22);
    EXPECT_EQ(restored.GetIndexInFlow(), 23);
    EXPECT_EQ(restored.GetLength(), 6);
    EXPECT_EQ(restored.GetDataCrc(), 77U);
    EXPECT_FALSE(restored.ToString().empty());
}

TEST(TestCacheSlice, SliceKeyValidationRejectsSentinelFields)
{
    EXPECT_TRUE(SliceKey(1, 2, FLOW_MEMORY, 3, 4).Validate());
    EXPECT_FALSE(SliceKey(NO_MAX_VALUE64, 2, FLOW_MEMORY, 3, 4).Validate());
    EXPECT_FALSE(SliceKey(1, NO_MAX_VALUE64, FLOW_MEMORY, 3, 4).Validate());
    EXPECT_FALSE(SliceKey(1, 2, FLOW_MEMORY, NO_MAX_VALUE64, 4).Validate());
}

TEST(TestCacheSlice, RejectsInvalidFlowTypeOnDeserializeAndCrc)
{
    std::vector<FlowAddr> addrs;
    addrs.emplace_back(303, 0, 16);
    Slice original(16, addrs, FLOW_MEMORY);
    std::vector<char> data(original.GetSerializeLen());
    uint64_t serializedLength = 0;
    ASSERT_EQ(original.Serialize(data.data(), data.size(), serializedLength), BIO_OK);

    FlowType invalidType = FLOW_BUTT;
    std::memcpy(data.data() + sizeof(uint32_t), &invalidType, sizeof(invalidType));
    Slice restored;
    EXPECT_EQ(restored.Deserialize(data.data(), data.size()), BIO_INVALID_PARAM);
    EXPECT_EQ(restored.GetFlowType(), FLOW_MEMORY);

    Slice invalidSlice(16, addrs, FLOW_BUTT);
    uint32_t crc = 0;
    EXPECT_EQ(invalidSlice.CalculateDataCrc(crc, 0, 16), BIO_INVALID_PARAM);
    EXPECT_EQ(invalidSlice.CalculateDataCrc(crc, 0, 0), BIO_INVALID_PARAM);
}

namespace {
class ScratchPoolLimitGuard {
public:
    ScratchPoolLimitGuard(uint64_t limitBytes, uint64_t waitTimeoutMs = 500)
        : mPrevLimitBytes(GetBatchReadScratchPoolStats().hardLimitBytes)
    {
        EXPECT_TRUE(ResetBatchReadScratchPoolForTest(limitBytes, waitTimeoutMs));
    }

    ~ScratchPoolLimitGuard()
    {
        EXPECT_TRUE(ResetBatchReadScratchPoolForTest(mPrevLimitBytes, 500));
    }

private:
    uint64_t mPrevLimitBytes = 0;
};
}

TEST(TestBatchReadScratchPool, DefaultConfigIsTwoGiBWithoutPrewarmAllocation)
{
    EXPECT_EQ(BDM_BATCH_READ_TEMP_POOL_MB.second, 2048);
    BioConfig::DaemonConfig defaultDaemonCfg;
    EXPECT_EQ(defaultDaemonCfg.bdmBatchReadTempPoolMb, 2048U);

    auto before = GetBatchReadScratchPoolStats();
    PrewarmBdmBatchTempBufferPool();
    auto after = GetBatchReadScratchPoolStats();
    EXPECT_EQ(after.hardLimitBytes, 2048ULL * 1024ULL * 1024ULL);
    EXPECT_EQ(after.allocatedBytes, before.allocatedBytes);
    EXPECT_EQ(after.cachedBlocks, before.cachedBlocks);
}

TEST(TestBatchReadScratchPool, PowerOfTwoBucketsAndLifoReuse)
{
    constexpr uint64_t POOL_LIMIT = 128ULL * 1024ULL * 1024ULL;
    ScratchPoolLimitGuard guard(POOL_LIMIT);

    EXPECT_EQ(AllocBatchReadScratchBuffer(0), nullptr);
    EXPECT_EQ(AllocBatchReadScratchBuffer((1ULL << 32) + 1ULL), nullptr);

    char *b1 = AllocBatchReadScratchBuffer(1);
    ASSERT_NE(b1, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(b1) % CACHE_SLOT_ALIGNMENT, 0U);
    EXPECT_EQ(GetBatchReadScratchPoolStats().allocatedBytes, 512ULL);

    char *b2 = AllocBatchReadScratchBuffer(513);
    ASSERT_NE(b2, nullptr);
    EXPECT_EQ(GetBatchReadScratchPoolStats().allocatedBytes, 512ULL + 1024ULL);

    char *b3 = AllocBatchReadScratchBuffer(369664);
    ASSERT_NE(b3, nullptr);
    EXPECT_EQ(GetBatchReadScratchPoolStats().allocatedBytes, 512ULL + 1024ULL + 524288ULL);

    char *b4 = AllocBatchReadScratchBuffer(33ULL * 1024ULL * 1024ULL);
    ASSERT_NE(b4, nullptr);
    EXPECT_EQ(GetBatchReadScratchPoolStats().allocatedBytes,
        512ULL + 1024ULL + 524288ULL + (64ULL * 1024ULL * 1024ULL));

    // Freeing 369664 B returns a 512 KiB block; allocating 393216 B reuses the exact same pointer.
    FreeBatchReadScratchBuffer(b3, 369664);
    EXPECT_EQ(GetBatchReadScratchPoolStats().cachedBytes, 524288ULL);
    char *b3Reuse = AllocBatchReadScratchBuffer(393216);
    EXPECT_EQ(b3Reuse, b3);
    EXPECT_EQ(GetBatchReadScratchPoolStats().cachedBytes, 0ULL);

    FreeBatchReadScratchBuffer(b1, 1);
    FreeBatchReadScratchBuffer(b2, 513);
    FreeBatchReadScratchBuffer(b3Reuse, 393216);
    FreeBatchReadScratchBuffer(b4, 33ULL * 1024ULL * 1024ULL);

    auto stats = GetBatchReadScratchPoolStats();
    EXPECT_EQ(stats.cachedBlocks, 4ULL);
    EXPECT_EQ(stats.cachedBytes, stats.allocatedBytes);
    EXPECT_LE(stats.allocatedBytes, POOL_LIMIT);
}

TEST(TestBatchReadScratchPool, CrossBucketLruEvictionRespectsHardLimitAndOrder)
{
    constexpr uint64_t KIB = 1024ULL;
    constexpr uint64_t POOL_LIMIT = 3584ULL * KIB; // 512 KiB + 1024 KiB + 2048 KiB
    ScratchPoolLimitGuard guard(POOL_LIMIT);

    char *b512k = AllocBatchReadScratchBuffer(512ULL * KIB);
    char *b1m = AllocBatchReadScratchBuffer(1024ULL * KIB);
    char *b2m = AllocBatchReadScratchBuffer(2048ULL * KIB);
    ASSERT_NE(b512k, nullptr);
    ASSERT_NE(b1m, nullptr);
    ASSERT_NE(b2m, nullptr);

    // Free in order b512k (oldest) -> b1m -> b2m (newest).
    FreeBatchReadScratchBuffer(b512k, 512ULL * KIB);
    FreeBatchReadScratchBuffer(b1m, 1024ULL * KIB);
    FreeBatchReadScratchBuffer(b2m, 2048ULL * KIB);

    // Touch b512k so LRU tail -> head becomes: b1m (oldest) -> b2m -> b512k (newest).
    char *b512kReuse = AllocBatchReadScratchBuffer(512ULL * KIB);
    EXPECT_EQ(b512kReuse, b512k);
    EXPECT_EQ(GetBatchReadScratchPoolStats().evictCount, 0ULL);
    FreeBatchReadScratchBuffer(b512kReuse, 512ULL * KIB);

    // Requesting 256 KiB must evict ONLY the LRU tail (b1m), keeping b2m and b512k intact.
    char *b256k = AllocBatchReadScratchBuffer(256ULL * KIB);
    ASSERT_NE(b256k, nullptr);
    auto stats = GetBatchReadScratchPoolStats();
    EXPECT_EQ(stats.evictCount, 1ULL);
    EXPECT_EQ(stats.cachedBlocks, 2ULL);
    EXPECT_EQ(stats.cachedBytes, 2560ULL * KIB);
    EXPECT_EQ(stats.allocatedBytes, 2816ULL * KIB);
    EXPECT_LE(stats.allocatedBytes, POOL_LIMIT);

    // Survivors b512k and b2m must hit directly without eviction.
    char *b512kCheck = AllocBatchReadScratchBuffer(512ULL * KIB);
    char *b2mCheck = AllocBatchReadScratchBuffer(2048ULL * KIB);
    EXPECT_EQ(b512kCheck, b512k);
    EXPECT_EQ(b2mCheck, b2m);
    EXPECT_EQ(GetBatchReadScratchPoolStats().evictCount, 1ULL);

    FreeBatchReadScratchBuffer(b256k, 256ULL * KIB);
    FreeBatchReadScratchBuffer(b512kCheck, 512ULL * KIB);
    FreeBatchReadScratchBuffer(b2mCheck, 2048ULL * KIB);
}

TEST(TestBatchReadScratchPool, HardLimitTryAllocWaitWakeupAndTimeout)
{
    constexpr uint64_t ONE_MIB = 1024ULL * 1024ULL;
    constexpr uint64_t POOL_LIMIT = 2ULL * ONE_MIB;
    ScratchPoolLimitGuard guard(POOL_LIMIT, 120);

    char *held = AllocBatchReadScratchBuffer(2ULL * ONE_MIB);
    ASSERT_NE(held, nullptr);

    // Non-blocking TryAlloc rejects immediately when hard limit is full.
    EXPECT_EQ(TryAllocBatchReadScratchBuffer(512), nullptr);
    auto stats = GetBatchReadScratchPoolStats();
    EXPECT_EQ(stats.waitCount, 0ULL);
    EXPECT_EQ(stats.limitFailCount, 1ULL);

    // Request larger than hardLimitBytes rejects immediately without entering wait loop.
    EXPECT_EQ(AllocBatchReadScratchBuffer(4ULL * ONE_MIB), nullptr);
    stats = GetBatchReadScratchPoolStats();
    EXPECT_EQ(stats.waitCount, 0ULL);
    EXPECT_EQ(stats.limitFailCount, 2ULL);

    // Blocking Alloc times out when nothing is freed.
    EXPECT_EQ(AllocBatchReadScratchBuffer(ONE_MIB), nullptr);
    stats = GetBatchReadScratchPoolStats();
    EXPECT_EQ(stats.waitCount, 1ULL);
    EXPECT_EQ(stats.limitFailCount, 3ULL);

    // Blocking Alloc wakes up promptly when another thread frees memory.
    std::thread releaser([held]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        FreeBatchReadScratchBuffer(held, 2ULL * ONE_MIB);
    });
    char *acquired = AllocBatchReadScratchBuffer(ONE_MIB);
    releaser.join();
    ASSERT_NE(acquired, nullptr);
    stats = GetBatchReadScratchPoolStats();
    EXPECT_LE(stats.allocatedBytes, POOL_LIMIT);
    EXPECT_EQ(stats.evictCount, 1ULL);
    FreeBatchReadScratchBuffer(acquired, ONE_MIB);
}

TEST(TestBatchReadScratchPool, ZeroLimitDisablesCachingAndResetRejectsActiveAllocations)
{
    constexpr uint64_t TWO_MIB = 2ULL * 1024ULL * 1024ULL;
    ScratchPoolLimitGuard guard(TWO_MIB);

    // Pooled active block prevents ResetForTest from corrupting accounting.
    char *pooled = AllocBatchReadScratchBuffer(512);
    ASSERT_NE(pooled, nullptr);
    EXPECT_FALSE(ResetBatchReadScratchPoolForTest(0));
    FreeBatchReadScratchBuffer(pooled, 512);
    ASSERT_TRUE(ResetBatchReadScratchPoolForTest(0));

    // Zero mode allocates 512B-aligned buffers directly without caching or power-of-2 bloat.
    char *b1 = AllocBatchReadScratchBuffer(1024);
    char *b2 = AllocBatchReadScratchBuffer(33ULL * 1024ULL * 1024ULL + 123ULL);
    ASSERT_NE(b1, nullptr);
    ASSERT_NE(b2, nullptr);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(b1) % CACHE_SLOT_ALIGNMENT, 0U);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(b2) % CACHE_SLOT_ALIGNMENT, 0U);
    EXPECT_EQ(AllocBatchReadScratchBuffer(0), nullptr);

    // Unpooled active block also blocks ResetForTest from switching back to pooled mode.
    EXPECT_FALSE(ResetBatchReadScratchPoolForTest(TWO_MIB));
    FreeBatchReadScratchBuffer(b1, 1024);
    FreeBatchReadScratchBuffer(b2, 33ULL * 1024ULL * 1024ULL + 123ULL);

    auto stats = GetBatchReadScratchPoolStats();
    EXPECT_EQ(stats.hardLimitBytes, 0ULL);
    EXPECT_EQ(stats.cachedBytes, 0ULL);
    EXPECT_EQ(stats.allocatedBytes, 0ULL);
    EXPECT_EQ(stats.cachedBlocks, 0ULL);
}

TEST(TestBatchReadScratchPool, WaitPastDeadlineDoesNotLaunchLateEviction)
{
    constexpr uint64_t ONE_MIB = 1024ULL * 1024ULL;
    constexpr uint64_t TWO_MIB = 2ULL * ONE_MIB;
    ScratchPoolLimitGuard guard(TWO_MIB, 40);

    // Waiting past deadline must not launch a fresh cross-bucket eviction even if another bucket is freed late.
    char *held = AllocBatchReadScratchBuffer(ONE_MIB);
    ASSERT_NE(held, nullptr);
    std::thread lateReleaser([held]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        FreeBatchReadScratchBuffer(held, ONE_MIB);
    });
    EXPECT_EQ(AllocBatchReadScratchBuffer(TWO_MIB), nullptr);
    lateReleaser.join();
    EXPECT_EQ(GetBatchReadScratchPoolStats().evictCount, 0ULL);

    // Without contention, 2 MiB succeeds cleanly (evicting the late-freed 1 MiB block).
    char *b2 = AllocBatchReadScratchBuffer(TWO_MIB);
    ASSERT_NE(b2, nullptr);
    EXPECT_EQ(GetBatchReadScratchPoolStats().evictCount, 1ULL);
    FreeBatchReadScratchBuffer(b2, TWO_MIB);
}
