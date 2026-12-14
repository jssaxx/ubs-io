/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
 *
 * ubs-io is licensed under the Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *      http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

#include <unistd.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <vector>
#include "bdm_core.h"
#include "bio_config_instance.h"
#include "cache_slice_operator.h"
#include "gtest/gtest.h"
#include "securec.h"

using namespace ock::bio;

namespace {
constexpr uint64_t CHUNK_SIZE = BDM_ALIGN_SIZE;
constexpr uint64_t DISK_SIZE = 16 * CHUNK_SIZE;
constexpr uint32_t SECTOR = CACHE_SLOT_ALIGNMENT;
constexpr uint64_t BUCKET = 17;
constexpr char GUARD = '#';
constexpr uint32_t GUARD_BYTES = 2;
using Sector = std::array<char, SECTOR>;

SlicePtr MemoryRange(char *data, uint32_t length)
{
    std::vector<FlowAddr> addresses{{reinterpret_cast<uint64_t>(data), 0, length}};
    return MakeRef<Slice>(length, addresses, FLOW_MEMORY);
}

WCacheSliceRefPtr AcquireLease(const SlicePtr &source)
{
    auto slice = MakeRef<WCacheSlice>(BUCKET, 0, 0, source->GetLength(), source->GetAddrs(), FLOW_DISK);
    auto lease = MakeRef<WCacheSliceRef>(slice);
    return lease != nullptr && lease->Aquire() ? lease : nullptr;
}

class TestBdmBatch : public testing::Test {
protected:
    void SetUp() override
    {
        BdmCreatePara para{};
        ASSERT_EQ(strcpy_s(para.name, sizeof(para.name), "./bio_batch_XXXXXX"), EOK);
        ASSERT_EQ(strcpy_s(para.sn, sizeof(para.sn), "batch"), EOK);
        int fd = mkstemp(para.name);
        ASSERT_GE(fd, 0);
        const int resizeResult = ftruncate(fd, DISK_SIZE);
        EXPECT_EQ(close(fd), 0);
        para.length = DISK_SIZE;
        para.minChunkSize = CHUNK_SIZE;
        para.maxChunkSize = CHUNK_SIZE;
        para.bdmId = BDM_MAX_NUM - 1;
        uint32_t id = BDM_INVALID_ID;
        const int ret = resizeResult == 0 ? BdmCreate(&para, &id) : BDM_CODE_ERR;
        EXPECT_EQ(unlink(para.name), 0);
        ASSERT_EQ(ret, BDM_CODE_OK);
        diskId = id;
        ASSERT_EQ(BdmAlloc(diskId, BUCKET, CHUNK_SIZE, CHUNK_SIZE, &chunkId), BDM_CODE_OK);
    }

    void TearDown() override
    {
        if (diskId != BDM_INVALID_ID) {
            EXPECT_EQ(BdmDestroy(diskId), BDM_CODE_OK);
        }
    }

    SlicePtr DiskRange(uint32_t offset, uint32_t length) const
    {
        std::vector<FlowAddr> addresses{{chunkId, offset, length}};
        return MakeRef<Slice>(length, addresses, FLOW_DISK);
    }

    uint32_t diskId{BDM_INVALID_ID};
    uint64_t chunkId{0};
};

TEST_F(TestBdmBatch, PipelineCopiesOnlySuccessfulEntriesAndReleasesLeases)
{
    alignas(SECTOR) Sector data{};
    data.fill('A');
    ASSERT_EQ(BdmWrite(chunkId, 0, data.data(), data.size()), BDM_CODE_OK);
    alignas(SECTOR) Sector direct{};
    Sector failed{};
    failed.fill(GUARD);
    const auto untouched = failed;
    auto source = DiskRange(0, SECTOR);
    // Only the second fragment crosses the chunk boundary. No partial data may escape the scratch buffer.
    std::vector<FlowAddr> fragments{{chunkId, 1, SECTOR - 1}, {chunkId, CHUNK_SIZE, 1}};
    auto broken = MakeRef<Slice>(SECTOR, fragments, FLOW_DISK);
    auto goodLease = AcquireLease(source);
    auto badLease = AcquireLease(broken);
    auto goodRef = goodLease;
    auto badRef = badLease;
    BResult goodResult = BIO_ERR;
    BResult badResult = BIO_ERR;
    auto executor = ExecutorService::Create(1);
    ASSERT_NE(executor, nullptr);
    ASSERT_TRUE(executor->Start());
    BdmCopyBatchContext batch(executor);
    ASSERT_EQ(batch.EnqueueDiskToMemory(source, MemoryRange(direct.data(), SECTOR), &goodResult, goodLease), BIO_OK);
    ASSERT_EQ(batch.EnqueueDiskToMemory(broken, MemoryRange(failed.data(), SECTOR), &badResult, badLease), BIO_OK);
    EXPECT_EQ(goodLease, nullptr);
    EXPECT_EQ(badLease, nullptr);
    EXPECT_EQ(goodResult, BIO_INNER_RETRY);
    EXPECT_EQ(badResult, BIO_INNER_RETRY);

    EXPECT_EQ(batch.Submit(), BIO_DISK_IOERR);
    EXPECT_EQ(goodResult, BIO_OK);
    EXPECT_EQ(badResult, BIO_DISK_IOERR);
    EXPECT_EQ(direct, data);
    EXPECT_EQ(failed, untouched);
    EXPECT_FALSE(goodRef->Test());
    EXPECT_FALSE(badRef->Test());
    EXPECT_TRUE(batch.Empty());
}

TEST_F(TestBdmBatch, PipelineJoinsUnalignedFragmentsWithoutCopyingSectorPadding)
{
    alignas(SECTOR) Sector data{};
    data.fill('A');
    ASSERT_EQ(BdmWrite(chunkId, 0, data.data(), data.size()), BDM_CODE_OK);
    data.fill('B');
    ASSERT_EQ(BdmWrite(chunkId, SECTOR, data.data(), data.size()), BDM_CODE_OK);
    constexpr uint32_t firstLength = 7;
    constexpr uint32_t length = SECTOR - 1;
    std::vector<FlowAddr> fragments{{chunkId, 1, firstLength}, {chunkId, SECTOR + 1, length - firstLength}};
    auto source = MakeRef<Slice>(length, fragments, FLOW_DISK);
    auto lease = AcquireLease(source);
    std::array<char, length + GUARD_BYTES> output{};
    output.fill(GUARD);
    auto executor = ExecutorService::Create(1);
    ASSERT_NE(executor, nullptr);
    ASSERT_TRUE(executor->Start());
    BdmCopyBatchContext batch(executor);
    ASSERT_EQ(batch.EnqueueDiskToTempThenCopy(source, MemoryRange(output.data() + 1, length), nullptr, lease), BIO_OK);

    ASSERT_EQ(batch.Submit(), BIO_OK);
    EXPECT_EQ(output.front(), GUARD);
    EXPECT_EQ(output.back(), GUARD);
    EXPECT_EQ(std::string(output.data() + 1, length),
              std::string(firstLength, 'A') + std::string(length - firstLength, 'B'));
}

TEST_F(TestBdmBatch, FailureInFirstWindowDoesNotCancelLaterReads)
{
    const auto &config = BioConfig::Instance()->GetDaemonConfig();
    // Force the oldest window to complete before the final partial window is submitted.
    const size_t count = config.bdmBatchReadWindowKeys * config.batchReadPipelineDepth + 1;
    alignas(SECTOR) Sector data{};
    data.fill('R');
    ASSERT_EQ(BdmWrite(chunkId, 0, data.data(), data.size()), BDM_CODE_OK);
    std::vector<char> output(count, GUARD);
    std::vector<BResult> results(count, BIO_ERR);
    auto valid = DiskRange(1, 1);
    auto invalid = DiskRange(CHUNK_SIZE, 1);
    BdmCopyBatchContext batch;
    for (size_t i = 0; i < count; ++i) {
        const auto &source = i == 0 ? invalid : valid;
        auto lease = AcquireLease(source);
        ASSERT_EQ(batch.EnqueueDiskToMemory(source, MemoryRange(&output[i], 1), &results[i], lease), BIO_OK);
    }
    EXPECT_FALSE(batch.Empty());
    EXPECT_EQ(batch.Submit(), BIO_DISK_IOERR);
    EXPECT_TRUE(batch.Empty());
    EXPECT_EQ(results.front(), BIO_DISK_IOERR);
    EXPECT_EQ(output.front(), GUARD);
    EXPECT_TRUE(std::all_of(results.begin() + 1, results.end(), [](BResult ret) { return ret == BIO_OK; }));
    EXPECT_TRUE(std::all_of(output.begin() + 1, output.end(), [](char value) { return value == 'R'; }));
}

TEST_F(TestBdmBatch, UnalignedWritePreservesBytesOnBothSidesOfSectorBoundary)
{
    constexpr uint32_t offset = SECTOR - 1;
    constexpr uint32_t length = 2;
    constexpr uint32_t sectorCount = 2;
    alignas(SECTOR) std::array<char, sectorCount * SECTOR> expected{};
    expected.fill(GUARD);
    ASSERT_EQ(BdmWrite(chunkId, 0, expected.data(), expected.size()), BDM_CODE_OK);
    std::array<char, length> input{'x', 'y'};
    ASSERT_EQ(BdmWrite(chunkId, offset, input.data(), input.size()), BDM_CODE_OK);
    std::copy(input.begin(), input.end(), expected.begin() + offset);

    alignas(SECTOR) decltype(expected) actual{};
    ASSERT_EQ(BdmRead(chunkId, 0, actual.data(), actual.size()), BDM_CODE_OK);
    EXPECT_EQ(actual, expected);
    std::array<char, length> output{};
    ASSERT_EQ(BdmRead(chunkId, offset, output.data(), output.size()), BDM_CODE_OK);
    EXPECT_EQ(output, input);
}

TEST_F(TestBdmBatch, CrossingAllocatedChunkEndRejectsTheWholeRequest)
{
    alignas(SECTOR) Sector data{};
    data.fill(GUARD);
    ASSERT_EQ(BdmWrite(chunkId, CHUNK_SIZE - SECTOR, data.data(), SECTOR), BDM_CODE_OK);
    const auto before = data;
    data.fill('X');
    constexpr uint64_t offset = CHUNK_SIZE - SECTOR + 1;
    EXPECT_EQ(BdmWrite(chunkId, offset, data.data(), SECTOR), BDM_CODE_CROSS_BOUND);
    EXPECT_EQ(BdmRead(chunkId, offset, data.data(), SECTOR), BDM_CODE_CROSS_BOUND);
    EXPECT_TRUE(std::all_of(data.begin(), data.end(), [](char value) { return value == 'X'; }));
    ASSERT_EQ(BdmRead(chunkId, CHUNK_SIZE - SECTOR, data.data(), SECTOR), BDM_CODE_OK);
    EXPECT_EQ(data, before);
}

TEST_F(TestBdmBatch, RejectedEntriesLeaveLeaseAndResultWithCaller)
{
    auto source = DiskRange(0, SECTOR);
    auto lease = AcquireLease(source);
    ASSERT_NE(lease, nullptr);
    Sector output{};
    auto target = MemoryRange(output.data(), output.size());
    BdmCopyBatchContext batch;
    BResult result = BIO_ERR;
    EXPECT_EQ(batch.EnqueueDiskToTempThenCopy(nullptr, target, &result, lease), BIO_INVALID_PARAM);
    EXPECT_EQ(batch.EnqueueDiskToTempThenCopy(source, nullptr, &result, lease), BIO_INVALID_PARAM);
    EXPECT_EQ(batch.EnqueueDiskToTempThenCopy(DiskRange(0, SECTOR - 1), target, &result, lease), BIO_INVALID_PARAM);
    EXPECT_EQ(batch.EnqueueDiskToTempThenCopy(target, target, &result, lease), BIO_INVALID_PARAM);
    EXPECT_EQ(batch.EnqueueDiskToTempThenCopy(source, source, &result, lease), BIO_INVALID_PARAM);
    EXPECT_EQ(batch.EnqueueDiskToMemory(target, source, &result, lease), BIO_INVALID_PARAM);
    EXPECT_EQ(result, BIO_ERR);
    EXPECT_TRUE(batch.Empty());
    EXPECT_EQ(batch.Submit(), BIO_OK);
    ASSERT_NE(lease, nullptr);
    EXPECT_TRUE(lease->Test());
    lease->Release();
}

TEST_F(TestBdmBatch, ScanAndCapacityReflectFreedChunks)
{
    uint64_t second = 0;
    ASSERT_EQ(BdmAlloc(diskId, BUCKET, 0, CHUNK_SIZE, &second), BDM_CODE_OK);
    ASSERT_EQ(BdmFree(diskId, CHUNK_SIZE, second), BDM_CODE_OK);
    uint64_t total = 0;
    uint64_t used = 0;
    ASSERT_EQ(BdmGetCapacity(diskId, &total, &used), BDM_CODE_OK);
    EXPECT_EQ(used, CHUNK_SIZE);
    uint64_t found = 0;
    uint64_t size = 0;
    uint64_t owner = 0;
    uint64_t offset = 0;
    ASSERT_EQ(BdmResetScanPool(diskId), BDM_CODE_OK);
    ASSERT_EQ(BdmGetNextUsedChunkId(diskId, &found, &size, &owner, &offset), BDM_CODE_OK);
    EXPECT_EQ(found, chunkId);
    EXPECT_EQ(size, CHUNK_SIZE);
    EXPECT_EQ(owner, BUCKET);
    EXPECT_EQ(offset, CHUNK_SIZE);
    EXPECT_EQ(BdmGetNextUsedChunkId(diskId, &found, &size, &owner, &offset), BDM_CODE_SCAN_OFF);

    ASSERT_EQ(BdmFree(diskId, CHUNK_SIZE, chunkId), BDM_CODE_OK);
    ASSERT_EQ(BdmResetScanPool(diskId), BDM_CODE_OK);
    EXPECT_EQ(BdmGetNextUsedChunkId(diskId, &found, &size, &owner, &offset), BDM_CODE_SCAN_OFF);
    ASSERT_EQ(BdmGetCapacity(diskId, &total, &used), BDM_CODE_OK);
    EXPECT_EQ(used, 0U);
    Sector data{};
    EXPECT_EQ(BdmRead(chunkId, 0, data.data(), data.size()), BDM_CODE_INVALID_CHUNK_ID);
    EXPECT_EQ(BdmWrite(chunkId, 0, data.data(), data.size()), BDM_CODE_INVALID_CHUNK_ID);
}

struct Completion {
    static void Record(void *context, int32_t result)
    {
        auto *completion = static_cast<Completion *>(context);
        ++completion->calls;
        completion->code = result;
    }

    uint32_t calls{0};
    int32_t code{BDM_CODE_OK};
};

TEST(TestBdmIoValidation, SingleRequestsRejectInvalidRangesBeforeDispatch)
{
    struct Range {
        uint64_t offset;
        uint64_t length;
    };
    const Range invalid[] = {
        {0, 0}, {0, BDM_MAX_CHUNK_LENGTH + 1}, {BDM_MAX_CHUNK_LENGTH + 1, 1}, {BDM_MAX_CHUNK_LENGTH, 1}};
    char data = GUARD;
    Completion completion;
    BdmIoCtx context{Completion::Record, &completion, {}};
    for (const auto &range : invalid) {
        SCOPED_TRACE(testing::Message() << "offset=" << range.offset << ", length=" << range.length);
        EXPECT_EQ(BdmRead(UINT64_MAX, range.offset, &data, range.length), BDM_CODE_INVALID_PARAM);
        EXPECT_EQ(BdmWrite(UINT64_MAX, range.offset, &data, range.length), BDM_CODE_INVALID_PARAM);
        EXPECT_EQ(BdmReadAsync(UINT64_MAX, range.offset, &data, range.length, &context), BDM_CODE_INVALID_PARAM);
        EXPECT_EQ(BdmWriteAsync(UINT64_MAX, range.offset, &data, range.length, &context), BDM_CODE_INVALID_PARAM);
    }
    EXPECT_EQ(BdmReadAsync(UINT64_MAX, 0, &data, 1, nullptr), BDM_CODE_ERR);
    EXPECT_EQ(BdmWriteAsync(UINT64_MAX, 0, &data, 1, nullptr), BDM_CODE_ERR);
    EXPECT_EQ(completion.calls, 0U);
    EXPECT_EQ(data, GUARD);
}

TEST(TestBdmIoValidation, BatchCompletesRejectedEntriesIndividually)
{
    for (auto submit : {BdmReadBatchAsync, BdmWriteBatchAsync}) {
        char data = GUARD;
        Completion invalidRange;
        Completion missingDisk;
        Completion noBuffer;
        BdmIoCtx rangeCtx{Completion::Record, &invalidRange, {}};
        BdmIoCtx diskCtx{Completion::Record, &missingDisk, {}};
        BdmIoCtx bufferCtx{Completion::Record, &noBuffer, {}};
        BdmBatchIo requests[] = {
            {UINT64_MAX, BDM_MAX_CHUNK_LENGTH, &data, 1, &rangeCtx},
            {UINT64_MAX, BDM_MAX_CHUNK_LENGTH - 1, &data, 1, &diskCtx},
            {UINT64_MAX, 0, nullptr, 1, &bufferCtx},
            {UINT64_MAX, 0, &data, 1, nullptr},
        };
        ASSERT_EQ(submit(requests, sizeof(requests) / sizeof(requests[0])), BDM_CODE_OK);
        EXPECT_EQ(invalidRange.calls, 1U);
        EXPECT_EQ(invalidRange.code, BDM_CODE_INVALID_PARAM);
        EXPECT_EQ(missingDisk.calls, 1U);
        EXPECT_EQ(missingDisk.code, BDM_CODE_NOT_EXIST);
        EXPECT_EQ(noBuffer.calls, 1U);
        EXPECT_EQ(noBuffer.code, BDM_CODE_ERR);
        EXPECT_EQ(data, GUARD);
    }
}
} // namespace
