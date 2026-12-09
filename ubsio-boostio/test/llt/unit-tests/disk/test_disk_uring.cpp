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

#include <semaphore.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "bdm_core.h"
#include "bdm_disk.h"
#include "cache_slice_operator.h"
#include "gtest/gtest.h"
#include "securec.h"

namespace {
constexpr uint32_t URING_TEST_BDM_ID = 27;
constexpr uint64_t URING_TEST_DISK_LEN = 1073741824UL;
constexpr uint64_t URING_TEST_CHUNK_LEN = 4194304UL;
constexpr uint64_t URING_TEST_IO_LEN = 4096UL;
constexpr char URING_CHILD_ENV[] = "BOOSTIO_URING_TEST_CHILD";
constexpr char FORCE_SYNC_ENV[] = "BOOSTIO_TEST_FORCE_SYNC_IO";

class TempUringDisk {
public:
    ~TempUringDisk()
    {
        if (!path.empty()) {
            static_cast<void>(unlink(path.c_str()));
        }
    }

    bool Create()
    {
        char name[] = "./bio_ut_bdm_uring_XXXXXX";
        int fd = mkstemp(name);
        if (fd < 0) {
            return false;
        }
        path = name;
        int ret = ftruncate(fd, URING_TEST_DISK_LEN);
        static_cast<void>(close(fd));
        return ret == 0;
    }

    std::string path{};
};

struct UringCallbackContext {
    sem_t semaphore;
    int32_t result{BDM_CODE_ERR};
    uint32_t count{0};
};

void UringCallback(void *context, int32_t result)
{
    auto *callback = static_cast<UringCallbackContext *>(context);
    callback->result = result;
    ++callback->count;
    static_cast<void>(sem_post(&callback->semaphore));
}

bool WaitForCallback(UringCallbackContext &context)
{
    timespec deadline{};
    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) {
        return false;
    }
    deadline.tv_sec += 10;
    int ret;
    do {
        ret = sem_timedwait(&context.semaphore, &deadline);
    } while (ret != 0 && errno == EINTR);
    return ret == 0;
}

ock::bio::SlicePtr MakeIoSlice(uint64_t chunkId, uint64_t length, ock::bio::FlowType type)
{
    std::vector<ock::bio::FlowAddr> addrs;
    addrs.emplace_back(chunkId, 0, length);
    return ock::bio::MakeRef<ock::bio::Slice>(length, addrs, type);
}

ock::bio::WCacheSliceRefPtr MakeIoLease(uint64_t length)
{
    std::vector<ock::bio::FlowAddr> addrs;
    auto slice = ock::bio::MakeRef<ock::bio::WCacheSlice>(1, 0, 0, length, addrs);
    auto lease = ock::bio::MakeRef<ock::bio::WCacheSliceRef>(slice);
    if (lease != nullptr && lease->Aquire()) {
        return lease;
    }
    return nullptr;
}

void VerifyAlignedSlotAndRangeIo(uint32_t bdmId, uint64_t chunkId)
{
    using namespace ock::bio;

    uint64_t chunkId2 = 0;
    ASSERT_EQ(BdmAlloc(bdmId, 7, 10, URING_TEST_CHUNK_LEN, &chunkId2), BDM_CODE_OK);

    void *slotWriteRaw = nullptr;
    void *slotReadRaw = nullptr;
    void *splitMemARaw = nullptr;
    void *splitMemBRaw = nullptr;
    ASSERT_EQ(posix_memalign(&slotWriteRaw, CACHE_SLOT_ALIGNMENT, URING_TEST_IO_LEN), 0);
    ASSERT_EQ(posix_memalign(&slotReadRaw, CACHE_SLOT_ALIGNMENT, URING_TEST_IO_LEN), 0);
    ASSERT_EQ(posix_memalign(&splitMemARaw, CACHE_SLOT_ALIGNMENT, CACHE_SLOT_ALIGNMENT), 0);
    ASSERT_EQ(posix_memalign(&splitMemBRaw, CACHE_SLOT_ALIGNMENT, CACHE_SLOT_ALIGNMENT * 2), 0);
    auto *slotWriteBuf = static_cast<char *>(slotWriteRaw);
    auto *slotReadBuf = static_cast<char *>(slotReadRaw);
    auto *splitMemA = static_cast<char *>(splitMemARaw);
    auto *splitMemB = static_cast<char *>(splitMemBRaw);

    // 1. CopySlot write and read of a 513 B object (1024 B slot) with poison guards.
    constexpr uint32_t PAYLOAD_LEN = 513;
    constexpr uint64_t SLOT_LEN = 1024;
    constexpr uint64_t SLOT_DISK_OFFSET = URING_TEST_IO_LEN * 2;
    std::memset(slotReadBuf, 0xEE, URING_TEST_IO_LEN);
    ASSERT_EQ(BdmWrite(chunkId, SLOT_DISK_OFFSET, slotReadBuf, SLOT_LEN * 2), BDM_CODE_OK);

    std::memset(slotWriteBuf, 0xDD, URING_TEST_IO_LEN);
    for (uint32_t i = 0; i < PAYLOAD_LEN; ++i) {
        slotWriteBuf[i] = static_cast<char>(0x31 + (i % 29));
    }
    std::vector<FlowAddr> memSlotAddrs{FlowAddr(reinterpret_cast<uint64_t>(slotWriteBuf), 0, PAYLOAD_LEN)};
    auto memSlot = MakeRef<Slice>(PAYLOAD_LEN, memSlotAddrs, FLOW_MEMORY);
    ASSERT_NE(memSlot, nullptr);
    memSlot->ClearSlotPadding();
    for (uint64_t pos = PAYLOAD_LEN; pos < SLOT_LEN; ++pos) {
        EXPECT_EQ(slotWriteBuf[pos], 0);
    }
    EXPECT_EQ(static_cast<unsigned char>(slotWriteBuf[SLOT_LEN]), 0xDDU);

    std::vector<FlowAddr> diskSlotAddrs{FlowAddr(chunkId, SLOT_DISK_OFFSET, PAYLOAD_LEN)};
    auto diskSlot = MakeRef<Slice>(PAYLOAD_LEN, diskSlotAddrs, FLOW_DISK);
    ASSERT_NE(diskSlot, nullptr);
    CacheSliceOperator op;
    EXPECT_EQ(op.Copy(slotWriteBuf, diskSlot), BIO_INVALID_PARAM);
    EXPECT_EQ(op.Copy(memSlot, diskSlot), BIO_INVALID_PARAM);
    auto misalignedDiskSlot = diskSlot->Split(1, CACHE_SLOT_ALIGNMENT);
    ASSERT_NE(misalignedDiskSlot, nullptr);
    EXPECT_EQ(op.Copy(slotWriteBuf, misalignedDiskSlot), BIO_INVALID_PARAM);
    ASSERT_EQ(BdmRead(chunkId, SLOT_DISK_OFFSET, slotReadBuf, SLOT_LEN), BDM_CODE_OK);
    EXPECT_TRUE(
        std::all_of(slotReadBuf, slotReadBuf + SLOT_LEN, [](char c) { return static_cast<unsigned char>(c) == 0xEE; }));
    ASSERT_EQ(op.CopySlot(memSlot, diskSlot), BIO_OK);

    std::memset(slotReadBuf, 0xCC, URING_TEST_IO_LEN);
    ASSERT_EQ(BdmRead(chunkId, SLOT_DISK_OFFSET, slotReadBuf, SLOT_LEN * 2), BDM_CODE_OK);
    EXPECT_EQ(std::memcmp(slotReadBuf, slotWriteBuf, PAYLOAD_LEN), 0);
    for (uint64_t pos = PAYLOAD_LEN; pos < SLOT_LEN; ++pos) {
        EXPECT_EQ(slotReadBuf[pos], 0);
    }
    for (uint64_t pos = SLOT_LEN; pos < SLOT_LEN * 2; ++pos) {
        EXPECT_EQ(static_cast<unsigned char>(slotReadBuf[pos]), 0xEEU);
    }

    std::memset(slotReadBuf, 0xCC, URING_TEST_IO_LEN);
    std::vector<FlowAddr> memReadAddrs{FlowAddr(reinterpret_cast<uint64_t>(slotReadBuf), 0, PAYLOAD_LEN)};
    auto memReadSlot = MakeRef<Slice>(PAYLOAD_LEN, memReadAddrs, FLOW_MEMORY);
    ASSERT_NE(memReadSlot, nullptr);
    ASSERT_EQ(op.CopySlot(diskSlot, memReadSlot), BIO_OK);
    EXPECT_EQ(std::memcmp(slotReadBuf, slotWriteBuf, PAYLOAD_LEN), 0);
    for (uint64_t pos = PAYLOAD_LEN; pos < SLOT_LEN; ++pos) {
        EXPECT_EQ(slotReadBuf[pos], 0);
    }
    EXPECT_EQ(static_cast<unsigned char>(slotReadBuf[SLOT_LEN]), 0xCCU);

    // 2. Arbitrary unaligned range read crossing a 512 B boundary into unaligned user memory.
    constexpr uint64_t RANGE_OFFSET = 37;
    constexpr uint32_t RANGE_LEN = 476;
    auto subDisk = diskSlot->Split(RANGE_OFFSET, RANGE_LEN);
    auto subMem = memSlot->Split(RANGE_OFFSET, RANGE_LEN);
    ASSERT_NE(subDisk, nullptr);
    ASSERT_NE(subMem, nullptr);

    std::vector<char> unalignedOut(RANGE_LEN + 2, 0x77);
    ASSERT_EQ(op.Copy(subDisk, unalignedOut.data() + 1, RANGE_LEN), BIO_OK);
    EXPECT_EQ(static_cast<unsigned char>(unalignedOut[0]), 0x77U);
    EXPECT_EQ(std::memcmp(unalignedOut.data() + 1, slotWriteBuf + RANGE_OFFSET, RANGE_LEN), 0);
    EXPECT_EQ(static_cast<unsigned char>(unalignedOut[RANGE_LEN + 1]), 0x77U);

    std::fill(unalignedOut.begin(), unalignedOut.end(), 0x77);
    std::vector<FlowAddr> rangeOutAddrs{FlowAddr(reinterpret_cast<uint64_t>(unalignedOut.data() + 1), 0, RANGE_LEN)};
    auto rangeOutSlice = MakeRef<Slice>(RANGE_LEN, rangeOutAddrs, FLOW_MEMORY);
    ASSERT_NE(rangeOutSlice, nullptr);
    ASSERT_EQ(op.Copy(subDisk, rangeOutSlice), BIO_OK);
    EXPECT_EQ(static_cast<unsigned char>(unalignedOut[0]), 0x77U);
    EXPECT_EQ(std::memcmp(unalignedOut.data() + 1, slotWriteBuf + RANGE_OFFSET, RANGE_LEN), 0);
    EXPECT_EQ(static_cast<unsigned char>(unalignedOut[RANGE_LEN + 1]), 0x77U);

    // 3. Mismatched chunk-split CopySlot: 2 memory fragments -> 1 disk fragment (1025 B / 1536 B slot).
    constexpr uint32_t SPLIT_LEN = 1025;
    constexpr uint64_t SPLIT_SLOT_LEN = 1536;
    constexpr uint64_t SPLIT_DISK_OFFSET = URING_TEST_IO_LEN * 4;
    std::memset(splitMemB, 0xBB, CACHE_SLOT_ALIGNMENT * 2);
    for (uint32_t i = 0; i < CACHE_SLOT_ALIGNMENT; ++i) {
        splitMemA[i] = static_cast<char>(0x10 + (i % 31));
    }
    for (uint32_t i = 0; i < SPLIT_LEN - CACHE_SLOT_ALIGNMENT; ++i) {
        splitMemB[i] = static_cast<char>(0x40 + (i % 37));
    }
    std::vector<FlowAddr> splitMemAddrs{
        FlowAddr(reinterpret_cast<uint64_t>(splitMemA), 0, CACHE_SLOT_ALIGNMENT),
        FlowAddr(reinterpret_cast<uint64_t>(splitMemB), 0, SPLIT_LEN - CACHE_SLOT_ALIGNMENT)};
    auto splitMemSlice = MakeRef<Slice>(SPLIT_LEN, splitMemAddrs, FLOW_MEMORY);
    ASSERT_NE(splitMemSlice, nullptr);
    splitMemSlice->ClearSlotPadding();
    for (uint64_t pos = SPLIT_LEN - CACHE_SLOT_ALIGNMENT; pos < CACHE_SLOT_ALIGNMENT * 2; ++pos) {
        EXPECT_EQ(splitMemB[pos], 0);
    }
    std::vector<FlowAddr> singleDiskAddrs{FlowAddr(chunkId, SPLIT_DISK_OFFSET, SPLIT_LEN)};
    auto singleDiskSlice = MakeRef<Slice>(SPLIT_LEN, singleDiskAddrs, FLOW_DISK);
    ASSERT_NE(singleDiskSlice, nullptr);
    ASSERT_EQ(op.CopySlot(splitMemSlice, singleDiskSlice), BIO_OK);

    std::memset(slotReadBuf, 0xCC, URING_TEST_IO_LEN);
    ASSERT_EQ(BdmRead(chunkId, SPLIT_DISK_OFFSET, slotReadBuf, SPLIT_SLOT_LEN), BDM_CODE_OK);
    EXPECT_EQ(std::memcmp(slotReadBuf, splitMemA, CACHE_SLOT_ALIGNMENT), 0);
    EXPECT_EQ(std::memcmp(slotReadBuf + CACHE_SLOT_ALIGNMENT, splitMemB, SPLIT_LEN - CACHE_SLOT_ALIGNMENT), 0);
    for (uint64_t pos = SPLIT_LEN; pos < SPLIT_SLOT_LEN; ++pos) {
        EXPECT_EQ(slotReadBuf[pos], 0);
    }

    // 4. Cross-chunk disk slot (512 B at tail of chunk1 + 1 B payload / 511 B padding at head of chunk2).
    std::vector<FlowAddr> splitDiskAddrs{
        FlowAddr(chunkId, URING_TEST_CHUNK_LEN - CACHE_SLOT_ALIGNMENT, CACHE_SLOT_ALIGNMENT), FlowAddr(chunkId2, 0, 1)};
    auto splitDiskSlice = MakeRef<Slice>(PAYLOAD_LEN, splitDiskAddrs, FLOW_DISK);
    ASSERT_NE(splitDiskSlice, nullptr);
    ASSERT_EQ(op.CopySlot(memSlot, splitDiskSlice), BIO_OK);

    std::memset(slotReadBuf, 0xCC, URING_TEST_IO_LEN);
    ASSERT_EQ(BdmRead(chunkId, URING_TEST_CHUNK_LEN - CACHE_SLOT_ALIGNMENT, slotReadBuf, CACHE_SLOT_ALIGNMENT),
              BDM_CODE_OK);
    ASSERT_EQ(BdmRead(chunkId2, 0, slotReadBuf + CACHE_SLOT_ALIGNMENT, CACHE_SLOT_ALIGNMENT), BDM_CODE_OK);
    EXPECT_EQ(std::memcmp(slotReadBuf, slotWriteBuf, PAYLOAD_LEN), 0);
    for (uint64_t pos = PAYLOAD_LEN; pos < SLOT_LEN; ++pos) {
        EXPECT_EQ(slotReadBuf[pos], 0);
    }

    std::memset(slotReadBuf, 0xCC, URING_TEST_IO_LEN);
    ASSERT_EQ(op.CopySlot(splitDiskSlice, memReadSlot), BIO_OK);
    EXPECT_EQ(std::memcmp(slotReadBuf, slotWriteBuf, PAYLOAD_LEN), 0);
    for (uint64_t pos = PAYLOAD_LEN; pos < SLOT_LEN; ++pos) {
        EXPECT_EQ(slotReadBuf[pos], 0);
    }

    // 5. Batch EnqueueDiskToMemory scratch fallback with both non-null result and nullptr result.
    std::vector<char> batchOut1(PAYLOAD_LEN + 2, 0x66);
    std::vector<char> batchOut2(RANGE_LEN + 2, 0x55);
    std::vector<FlowAddr> batchOut1Addrs{FlowAddr(reinterpret_cast<uint64_t>(batchOut1.data() + 1), 0, PAYLOAD_LEN)};
    std::vector<FlowAddr> batchOut2Addrs{FlowAddr(reinterpret_cast<uint64_t>(batchOut2.data() + 1), 0, RANGE_LEN)};
    auto batchSlice1 = MakeRef<Slice>(PAYLOAD_LEN, batchOut1Addrs, FLOW_MEMORY);
    auto batchSlice2 = MakeRef<Slice>(RANGE_LEN, batchOut2Addrs, FLOW_MEMORY);
    auto lease1 = MakeIoLease(PAYLOAD_LEN);
    auto lease2 = MakeIoLease(RANGE_LEN);
    ASSERT_NE(batchSlice1, nullptr);
    ASSERT_NE(batchSlice2, nullptr);
    ASSERT_NE(lease1, nullptr);
    ASSERT_NE(lease2, nullptr);

    BdmCopyBatchContext batch;
    BResult batchRet = BIO_ERR;
    ASSERT_EQ(batch.EnqueueDiskToMemory(splitDiskSlice, batchSlice1, &batchRet, lease1), BIO_OK);
    ASSERT_EQ(batch.EnqueueDiskToMemory(subDisk, batchSlice2, nullptr, lease2), BIO_OK);
    ASSERT_EQ(batch.Submit(), BIO_OK);
    EXPECT_EQ(batchRet, BIO_OK);
    EXPECT_EQ(static_cast<unsigned char>(batchOut1[0]), 0x66U);
    EXPECT_EQ(std::memcmp(batchOut1.data() + 1, slotWriteBuf, PAYLOAD_LEN), 0);
    EXPECT_EQ(static_cast<unsigned char>(batchOut1[PAYLOAD_LEN + 1]), 0x66U);
    EXPECT_EQ(static_cast<unsigned char>(batchOut2[0]), 0x55U);
    EXPECT_EQ(std::memcmp(batchOut2.data() + 1, slotWriteBuf + RANGE_OFFSET, RANGE_LEN), 0);
    EXPECT_EQ(static_cast<unsigned char>(batchOut2[RANGE_LEN + 1]), 0x55U);

    // 6. CRC parity across memory, single-chunk disk, cross-chunk disk, unaligned range, and 0-length slice.
    uint32_t memCrc = 0;
    uint32_t diskCrc = 0;
    uint32_t splitDiskCrc = 0;
    uint32_t subMemCrc = 0;
    uint32_t subDiskCrc = 0;
    uint32_t memZeroCrc = 1;
    uint32_t diskZeroCrc = 2;
    ASSERT_EQ(memSlot->CalculateDataCrc(memCrc, 0, PAYLOAD_LEN), BIO_OK);
    ASSERT_EQ(diskSlot->CalculateDataCrc(diskCrc, 0, PAYLOAD_LEN), BIO_OK);
    ASSERT_EQ(splitDiskSlice->CalculateDataCrc(splitDiskCrc, 0, PAYLOAD_LEN), BIO_OK);
    ASSERT_EQ(subMem->CalculateDataCrc(subMemCrc, 0, RANGE_LEN), BIO_OK);
    ASSERT_EQ(subDisk->CalculateDataCrc(subDiskCrc, 0, RANGE_LEN), BIO_OK);
    ASSERT_EQ(memSlot->CalculateDataCrc(memZeroCrc, 0, 0), BIO_OK);
    ASSERT_EQ(diskSlot->CalculateDataCrc(diskZeroCrc, 0, 0), BIO_OK);
    EXPECT_EQ(diskCrc, memCrc);
    EXPECT_EQ(splitDiskCrc, memCrc);
    EXPECT_EQ(subDiskCrc, subMemCrc);
    EXPECT_EQ(diskZeroCrc, memZeroCrc);

    EXPECT_EQ(BdmFree(bdmId, URING_TEST_CHUNK_LEN, chunkId2), BDM_CODE_OK);
    free(slotWriteRaw);
    free(slotReadRaw);
    free(splitMemARaw);
    free(splitMemBRaw);
}

void VerifyVirtualDiskAttach()
{
    constexpr uint32_t slotCount = BDM_VIRTUAL_LAYOUT_SLOT_NUM - 1;
    constexpr uint32_t slotIndex = 1;
    constexpr uint32_t missingId = 0;
    constexpr uint32_t onlineId = 1;
    constexpr uint32_t initialCount = 2;
    constexpr uint64_t regionSize = URING_TEST_DISK_LEN / BDM_VIRTUAL_LAYOUT_SLOT_NUM;
    TempUringDisk online;
    TempUringDisk extra;
    TempUringDisk replacement;
    ASSERT_TRUE(online.Create());
    ASSERT_TRUE(extra.Create());
    ASSERT_TRUE(replacement.Create());

    DiskDevices disks{};
    disks.num = initialCount;
    disks.diskCaps[missingId] = URING_TEST_DISK_LEN;
    // A regular file as parent guarantees ENOTDIR without touching any external path.
    ASSERT_GT(sprintf_s(disks.list[missingId].path, DISK_PATH_LEN, "%s/missing", online.path.c_str()), 0);
    ASSERT_EQ(strcpy_s(disks.list[onlineId].path, DISK_PATH_LEN, online.path.c_str()), EOK);
    EXPECT_EQ(BdmStartVirtual(&disks, URING_TEST_CHUNK_LEN, slotCount, slotCount), BDM_CODE_INVALID_PARAM);
    disks.diskCaps[onlineId] = URING_TEST_CHUNK_LEN;
    EXPECT_EQ(BdmStartVirtual(&disks, URING_TEST_CHUNK_LEN, slotIndex, slotCount), BDM_CODE_INVALID_PARAM);
    EXPECT_EQ(BdmGetDiskCount(), 0U);
    disks.diskCaps[onlineId] = URING_TEST_DISK_LEN;
    ASSERT_EQ(BdmStartVirtual(&disks, URING_TEST_CHUNK_LEN, slotIndex, slotCount), BDM_CODE_OK);
    EXPECT_EQ(BdmGetDiskCount(), 1U);
    EXPECT_EQ(BdmGetDiskStatus(missingId), BDM_DISK_STATE_FAULT);
    EXPECT_EQ(BdmGetDiskStatus(onlineId), BDM_DISK_STATE_NORMAL);

    uint32_t id = BDM_INVALID_ID;
    uint64_t capacity = 0;
    EXPECT_EQ(BdmAttachDiskAt(&extra.path[0], URING_TEST_CHUNK_LEN, URING_TEST_DISK_LEN, initialCount, &capacity),
              BDM_CODE_INVALID_PARAM);
    EXPECT_EQ(BdmAttachDisk(&extra.path[0], URING_TEST_CHUNK_LEN, URING_TEST_CHUNK_LEN, &id, &capacity),
              BDM_CODE_INVALID_PARAM);
    EXPECT_EQ(id, BDM_INVALID_ID);
    EXPECT_EQ(BdmGetDiskCount(), 1U);
    ASSERT_EQ(BdmAttachDisk(&extra.path[0], URING_TEST_CHUNK_LEN, URING_TEST_DISK_LEN, &id, &capacity), BDM_CODE_OK);
    EXPECT_EQ(id, initialCount);
    EXPECT_EQ(capacity, regionSize);
    EXPECT_EQ(BdmGetDiskCount(), initialCount);
    uint64_t total = 0;
    uint64_t used = 0;
    ASSERT_EQ(BdmGetCapacity(id, &total, &used), BDM_CODE_OK);
    EXPECT_EQ(used, 0U);
    EXPECT_GT(total, 0U);
    EXPECT_LE(total, regionSize);

    // An attach retry returns the same id and the usable capacity, without consuming another slot.
    id = BDM_INVALID_ID;
    ASSERT_EQ(BdmAttachDisk(&extra.path[0], URING_TEST_CHUNK_LEN, URING_TEST_DISK_LEN, &id, &capacity), BDM_CODE_OK);
    EXPECT_EQ(id, initialCount);
    EXPECT_EQ(capacity, total);
    EXPECT_EQ(BdmUpdate(&extra.path[0], URING_TEST_CHUNK_LEN, URING_TEST_DISK_LEN), BDM_CODE_OK);
    EXPECT_EQ(BdmGetDiskCount(), initialCount);

    ASSERT_EQ(BdmAttachDiskAt(&replacement.path[0], URING_TEST_CHUNK_LEN, URING_TEST_DISK_LEN, missingId, &capacity),
              BDM_CODE_OK);
    EXPECT_EQ(BdmGetDiskStatus(missingId), BDM_DISK_STATE_NORMAL);
    EXPECT_EQ(BdmGetDiskCount(), initialCount + 1);
    EXPECT_EQ(capacity, total);
    uint64_t chunk = 0;
    ASSERT_EQ(BdmAlloc(missingId, 1, 0, URING_TEST_CHUNK_LEN, &chunk), BDM_CODE_OK);
    char path[BDM_NAME_LEN]{};
    uint64_t offset = 0;
    ASSERT_EQ(BdmParseChunkId(chunk, &offset, path), BDM_CODE_OK);
    EXPECT_EQ(replacement.path, path);
    EXPECT_GE(offset, slotIndex * regionSize);
    EXPECT_LE(offset + URING_TEST_CHUNK_LEN, (slotIndex + 1) * regionSize);
    EXPECT_EQ(BdmFree(missingId, URING_TEST_CHUNK_LEN, chunk), BDM_CODE_OK);
}

void VerifyBatchScratchPoolHardLimitAndDrain(uint64_t chunkId, const void *expectedData)
{
    using namespace ock::bio;
    const uint64_t prevLimit = GetBatchReadScratchPoolStats().hardLimitBytes;
    auto diskSlice = MakeIoSlice(chunkId, URING_TEST_IO_LEN, FLOW_DISK);
    ASSERT_NE(diskSlice, nullptr);

    auto copyExecutor = ExecutorService::Create(2, 128);
    ASSERT_NE(copyExecutor, nullptr);
    ASSERT_TRUE(copyExecutor->Start());

    // 1. Two concurrent threads each submit 6 windows (128 * 4 KiB = 512 KiB/window) with copy pipeline enabled,
    //    while pool hard limit is 1 MiB (only 2 windows globally). Drain-on-exhaustion must avoid deadlock and succeed.
    constexpr uint64_t TIGHT_POOL_LIMIT = 1024ULL * 1024ULL;
    constexpr uint32_t THREADS = 2;
    constexpr uint32_t KEYS_PER_THREAD = 128 * 6;
    ASSERT_TRUE(ResetBatchReadScratchPoolForTest(TIGHT_POOL_LIMIT, 500));

    std::vector<std::thread> workers;
    std::vector<BResult> submitRets(THREADS, BIO_ERR);
    std::vector<uint32_t> dataMismatches(THREADS, 0);
    for (uint32_t t = 0; t < THREADS; ++t) {
        workers.emplace_back([&, t]() {
            BdmCopyBatchContext ctx(copyExecutor);
            std::vector<std::vector<char>> bufs(KEYS_PER_THREAD, std::vector<char>(URING_TEST_IO_LEN + 1, 0));
            std::vector<BResult> results(KEYS_PER_THREAD, BIO_ERR);
            for (uint32_t i = 0; i < KEYS_PER_THREAD; ++i) {
                auto dst = MakeIoSlice(reinterpret_cast<uint64_t>(bufs[i].data() + 1), URING_TEST_IO_LEN, FLOW_MEMORY);
                auto lease = MakeIoLease(URING_TEST_IO_LEN);
                if (dst == nullptr || lease == nullptr ||
                    ctx.EnqueueDiskToTempThenCopy(diskSlice, dst, &results[i], lease) != BIO_OK) {
                    submitRets[t] = BIO_ERR;
                    return;
                }
            }
            submitRets[t] = ctx.Submit();
            for (uint32_t i = 0; i < KEYS_PER_THREAD; ++i) {
                if (results[i] != BIO_OK || std::memcmp(bufs[i].data() + 1, expectedData, URING_TEST_IO_LEN) != 0) {
                    ++dataMismatches[t];
                }
            }
        });
    }
    for (auto &w : workers) {
        w.join();
    }
    for (uint32_t t = 0; t < THREADS; ++t) {
        EXPECT_EQ(submitRets[t], BIO_OK);
        EXPECT_EQ(dataMismatches[t], 0U);
    }
    auto stats = GetBatchReadScratchPoolStats();
    EXPECT_LE(stats.allocatedBytes, TIGHT_POOL_LIMIT);

    // 2. Small pool (256 KiB) auto-splits 128 * 4 KiB (512 KiB) into two 256 KiB windows so all small keys succeed.
    constexpr uint64_t SMALL_POOL_LIMIT = 256ULL * 1024ULL;
    ASSERT_TRUE(ResetBatchReadScratchPoolForTest(SMALL_POOL_LIMIT, 200));
    BdmCopyBatchContext splitCtx(copyExecutor);
    std::vector<std::vector<char>> splitBufs(128, std::vector<char>(URING_TEST_IO_LEN + 1, 0));
    std::vector<BResult> splitResults(128, BIO_ERR);
    for (uint32_t i = 0; i < 128; ++i) {
        auto dst = MakeIoSlice(reinterpret_cast<uint64_t>(splitBufs[i].data() + 1), URING_TEST_IO_LEN, FLOW_MEMORY);
        auto lease = MakeIoLease(URING_TEST_IO_LEN);
        ASSERT_NE(dst, nullptr);
        ASSERT_NE(lease, nullptr);
        ASSERT_EQ(splitCtx.EnqueueDiskToTempThenCopy(diskSlice, dst, &splitResults[i], lease), BIO_OK);
    }
    EXPECT_EQ(splitCtx.Submit(), BIO_OK);
    for (uint32_t i = 0; i < 128; ++i) {
        EXPECT_EQ(splitResults[i], BIO_OK);
        EXPECT_EQ(std::memcmp(splitBufs[i].data() + 1, expectedData, URING_TEST_IO_LEN), 0);
    }
    EXPECT_LE(GetBatchReadScratchPoolStats().allocatedBytes, SMALL_POOL_LIMIT);

    // 3. Single entry (4 KiB) larger than pool hard limit (2 KiB) fails immediately without waiting.
    constexpr uint64_t TINY_LIMIT = 2048ULL;
    ASSERT_TRUE(ResetBatchReadScratchPoolForTest(TINY_LIMIT, 500));
    BdmCopyBatchContext oversizeCtx(copyExecutor);
    std::vector<std::vector<char>> oversizeBufs(4, std::vector<char>(URING_TEST_IO_LEN + 1, 0));
    std::vector<BResult> oversizeResults(4, BIO_OK);
    for (uint32_t i = 0; i < 4; ++i) {
        auto dst = MakeIoSlice(reinterpret_cast<uint64_t>(oversizeBufs[i].data() + 1), URING_TEST_IO_LEN, FLOW_MEMORY);
        auto lease = MakeIoLease(URING_TEST_IO_LEN);
        ASSERT_NE(dst, nullptr);
        ASSERT_NE(lease, nullptr);
        ASSERT_EQ(oversizeCtx.EnqueueDiskToTempThenCopy(diskSlice, dst, &oversizeResults[i], lease), BIO_OK);
    }
    EXPECT_EQ(oversizeCtx.Submit(), BIO_ALLOC_FAIL);
    EXPECT_EQ(GetBatchReadScratchPoolStats().waitCount, 0ULL);
    for (uint32_t i = 0; i < 4; ++i) {
        EXPECT_EQ(oversizeResults[i], BIO_ALLOC_FAIL);
    }

    // 4. Mixed direct + temp window: when temp alloc fails at hard limit, direct key must still succeed intact.
    constexpr uint64_t MIXED_LIMIT = 8192ULL;
    ASSERT_TRUE(ResetBatchReadScratchPoolForTest(MIXED_LIMIT, 50));
    char *occupied = AllocBatchReadScratchBuffer(MIXED_LIMIT);
    ASSERT_NE(occupied, nullptr);

    void *alignedOut = nullptr;
    ASSERT_EQ(posix_memalign(&alignedOut, CACHE_SLOT_ALIGNMENT, URING_TEST_IO_LEN), 0);
    ASSERT_NE(alignedOut, nullptr);
    std::memset(alignedOut, 0, URING_TEST_IO_LEN);
    std::vector<char> unalignedOut(URING_TEST_IO_LEN + 1, 0);

    auto directDst = MakeIoSlice(reinterpret_cast<uint64_t>(alignedOut), URING_TEST_IO_LEN, FLOW_MEMORY);
    auto tempDst = MakeIoSlice(reinterpret_cast<uint64_t>(unalignedOut.data() + 1), URING_TEST_IO_LEN, FLOW_MEMORY);
    auto directLease = MakeIoLease(URING_TEST_IO_LEN);
    auto tempLease = MakeIoLease(URING_TEST_IO_LEN);
    ASSERT_NE(directDst, nullptr);
    ASSERT_NE(tempDst, nullptr);
    ASSERT_NE(directLease, nullptr);
    ASSERT_NE(tempLease, nullptr);

    BdmCopyBatchContext mixedCtx(copyExecutor);
    BResult directRet = BIO_ERR;
    BResult tempRet = BIO_OK;
    ASSERT_EQ(mixedCtx.EnqueueDiskToMemory(diskSlice, directDst, &directRet, directLease), BIO_OK);
    ASSERT_EQ(mixedCtx.EnqueueDiskToMemory(diskSlice, tempDst, &tempRet, tempLease), BIO_OK);
    EXPECT_EQ(mixedCtx.Submit(), BIO_ALLOC_FAIL);
    EXPECT_EQ(directRet, BIO_OK);
    EXPECT_EQ(std::memcmp(alignedOut, expectedData, URING_TEST_IO_LEN), 0);
    EXPECT_EQ(tempRet, BIO_ALLOC_FAIL);

    free(alignedOut);
    FreeBatchReadScratchBuffer(occupied, MIXED_LIMIT);
    copyExecutor->Stop();
    EXPECT_TRUE(ResetBatchReadScratchPoolForTest(prevLimit, 500));
}
} // namespace

extern "C" void __gcov_dump(void);

void RunUringScenario()
{
    ASSERT_EQ(BdmExit(), BDM_CODE_OK);
    const bool forceSync = std::getenv(FORCE_SYNC_ENV) != nullptr;
    ASSERT_EQ(BdmSetIoEngine(forceSync ? "sync" : "io_uring"), BDM_CODE_OK);
    ASSERT_EQ(BdmSetUringSqpollMode("disabled"), BDM_CODE_OK);
    ASSERT_EQ(BdmSetSyncWorkerNum(1), BDM_CODE_OK);

    int32_t initRet = BdmInit();
    if (initRet != BDM_CODE_OK && !forceSync) {
        std::fprintf(stderr, "io_uring init unavailable (ret=%d); retrying disk scenario with sync I/O\n", initRet);
        ASSERT_EQ(BdmSetIoEngine("sync"), BDM_CODE_OK);
        initRet = BdmInit();
    }
    ASSERT_EQ(initRet, BDM_CODE_OK);

    BdmSetNormalDiskNum(1);
    TempUringDisk disk;
    ASSERT_TRUE(disk.Create());

    BdmCreatePara para = {};
    ASSERT_EQ(strncpy_s(para.name, sizeof(para.name), disk.path.c_str(), disk.path.size()), EOK);
    ASSERT_GE(sprintf_s(para.sn, sizeof(para.sn), "uring_%u", URING_TEST_BDM_ID), 0);
    para.length = URING_TEST_DISK_LEN;
    para.bdmId = URING_TEST_BDM_ID;
    para.minChunkSize = URING_TEST_CHUNK_LEN;
    para.maxChunkSize = URING_TEST_CHUNK_LEN;

    uint32_t createdId = BDM_INVALID_ID;
    ASSERT_EQ(BdmCreate(&para, &createdId), BDM_CODE_OK);
    ASSERT_EQ(createdId, URING_TEST_BDM_ID);

    char path[BDM_NAME_LEN] = {};
    EXPECT_EQ(BdmGetDiskPath(createdId, nullptr, sizeof(path)), BDM_CODE_ERR);
    EXPECT_EQ(BdmGetDiskPath(createdId, path, 0), BDM_CODE_ERR);
    EXPECT_EQ(BdmGetDiskPath(BDM_INVALID_ID, path, sizeof(path)), BDM_CODE_NOT_EXIST);
    ASSERT_EQ(BdmGetDiskPath(createdId, path, sizeof(path)), BDM_CODE_OK);
    EXPECT_STREQ(path, disk.path.c_str());

    uint64_t chunkId = 0;
    ASSERT_EQ(BdmAlloc(createdId, 7, 9, URING_TEST_CHUNK_LEN, &chunkId), BDM_CODE_OK);
    uint64_t parsedOffset = 0;
    char parsedPath[BDM_NAME_LEN] = {};
    EXPECT_EQ(BdmParseChunkId(chunkId, &parsedOffset, nullptr), BDM_CODE_INVALID_PARAM);
    ASSERT_EQ(BdmParseChunkId(chunkId, &parsedOffset, parsedPath), BDM_CODE_OK);
    EXPECT_STREQ(parsedPath, disk.path.c_str());

    void *writeBuffer = nullptr;
    void *readBuffer = nullptr;
    ASSERT_EQ(posix_memalign(&writeBuffer, URING_TEST_IO_LEN, URING_TEST_IO_LEN * 2), 0);
    ASSERT_EQ(posix_memalign(&readBuffer, URING_TEST_IO_LEN, URING_TEST_IO_LEN * 2), 0);
    ASSERT_NE(writeBuffer, nullptr);
    ASSERT_NE(readBuffer, nullptr);
    ASSERT_EQ(memset_s(writeBuffer, URING_TEST_IO_LEN * 2, 0x5A, URING_TEST_IO_LEN * 2), EOK);
    ASSERT_EQ(memset_s(readBuffer, URING_TEST_IO_LEN * 2, 0, URING_TEST_IO_LEN * 2), EOK);

    ASSERT_EQ(BdmWrite(chunkId, 0, writeBuffer, URING_TEST_IO_LEN), BDM_CODE_OK);
    ASSERT_EQ(BdmRead(chunkId, 0, readBuffer, URING_TEST_IO_LEN), BDM_CODE_OK);
    EXPECT_EQ(memcmp(writeBuffer, readBuffer, URING_TEST_IO_LEN), 0);

    UringCallbackContext singleWrite;
    ASSERT_EQ(sem_init(&singleWrite.semaphore, 0, 0), 0);
    BdmIoCtx singleWriteIo{UringCallback, &singleWrite};
    ASSERT_EQ(BdmWriteAsync(chunkId, URING_TEST_IO_LEN, writeBuffer, URING_TEST_IO_LEN, &singleWriteIo), BDM_CODE_OK);
    ASSERT_TRUE(WaitForCallback(singleWrite));
    EXPECT_EQ(singleWrite.result, BDM_CODE_OK);
    EXPECT_EQ(sem_destroy(&singleWrite.semaphore), 0);

    UringCallbackContext singleRead;
    ASSERT_EQ(sem_init(&singleRead.semaphore, 0, 0), 0);
    BdmIoCtx singleReadIo{UringCallback, &singleRead};
    ASSERT_EQ(BdmReadAsync(chunkId, URING_TEST_IO_LEN, readBuffer, URING_TEST_IO_LEN, &singleReadIo), BDM_CODE_OK);
    ASSERT_TRUE(WaitForCallback(singleRead));
    EXPECT_EQ(singleRead.result, BDM_CODE_OK);
    EXPECT_EQ(sem_destroy(&singleRead.semaphore), 0);

    UringCallbackContext batchContexts[2];
    BdmIoCtx batchIoContexts[2] = {{UringCallback, &batchContexts[0]}, {UringCallback, &batchContexts[1]}};
    BdmBatchIo batch[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        ASSERT_EQ(sem_init(&batchContexts[i].semaphore, 0, 0), 0);
        batch[i].chunkId = chunkId;
        batch[i].offset = i * URING_TEST_IO_LEN;
        batch[i].buf = static_cast<char *>(readBuffer) + i * URING_TEST_IO_LEN;
        batch[i].len = URING_TEST_IO_LEN;
        batch[i].ioCtx = &batchIoContexts[i];
    }
    ASSERT_EQ(BdmReadBatchAsync(batch, 2), BDM_CODE_OK);
    for (uint32_t i = 0; i < 2; ++i) {
        ASSERT_TRUE(WaitForCallback(batchContexts[i]));
        EXPECT_EQ(batchContexts[i].result, BDM_CODE_OK);
        EXPECT_EQ(sem_destroy(&batchContexts[i].semaphore), 0);
    }

    auto diskSlice = MakeIoSlice(chunkId, URING_TEST_IO_LEN, ock::bio::FLOW_DISK);
    auto directSlice = MakeIoSlice(reinterpret_cast<uint64_t>(readBuffer), URING_TEST_IO_LEN, ock::bio::FLOW_MEMORY);
    auto writeSlice = MakeIoSlice(reinterpret_cast<uint64_t>(writeBuffer), URING_TEST_IO_LEN, ock::bio::FLOW_MEMORY);
    ASSERT_NE(diskSlice, nullptr);
    ASSERT_NE(directSlice, nullptr);
    ASSERT_NE(writeSlice, nullptr);
    ock::bio::CacheSliceOperator sliceOperator;
    ASSERT_EQ(sliceOperator.Copy(writeSlice, diskSlice), ock::bio::BIO_OK);
    ASSERT_EQ(memset_s(readBuffer, URING_TEST_IO_LEN, 0, URING_TEST_IO_LEN), EOK);
    ASSERT_EQ(sliceOperator.Copy(diskSlice, directSlice), ock::bio::BIO_OK);
    EXPECT_EQ(memcmp(writeBuffer, readBuffer, URING_TEST_IO_LEN), 0);
    ASSERT_EQ(sliceOperator.Copy(static_cast<const char *>(writeBuffer), diskSlice), ock::bio::BIO_OK);
    ASSERT_EQ(memset_s(readBuffer, URING_TEST_IO_LEN, 0, URING_TEST_IO_LEN), EOK);
    ASSERT_EQ(sliceOperator.Copy(diskSlice, static_cast<char *>(readBuffer), URING_TEST_IO_LEN), ock::bio::BIO_OK);
    EXPECT_EQ(memcmp(writeBuffer, readBuffer, URING_TEST_IO_LEN), 0);
    ASSERT_EQ(memset_s(readBuffer, URING_TEST_IO_LEN, 0, URING_TEST_IO_LEN), EOK);

    ock::bio::BdmCopyBatchContext direct;
    ock::bio::BResult directResult = ock::bio::BIO_ERR;
    ock::bio::WCacheSliceRefPtr missingLease;
    EXPECT_EQ(direct.EnqueueDiskToMemory(diskSlice, directSlice, &directResult, missingLease),
              ock::bio::BIO_INVALID_PARAM);
    auto directLease = MakeIoLease(URING_TEST_IO_LEN);
    ASSERT_NE(directLease, nullptr);
    ASSERT_EQ(direct.EnqueueDiskToMemory(diskSlice, directSlice, &directResult, directLease), ock::bio::BIO_OK);
    EXPECT_FALSE(direct.Empty());
    ASSERT_EQ(direct.Submit(), ock::bio::BIO_OK);
    EXPECT_TRUE(direct.Empty());
    EXPECT_EQ(directResult, ock::bio::BIO_OK);
    EXPECT_EQ(memcmp(writeBuffer, readBuffer, URING_TEST_IO_LEN), 0);

    std::vector<char> unalignedBuffer(URING_TEST_IO_LEN + 1, 0);
    auto tempSlice =
        MakeIoSlice(reinterpret_cast<uint64_t>(unalignedBuffer.data() + 1), URING_TEST_IO_LEN, ock::bio::FLOW_MEMORY);
    ASSERT_NE(tempSlice, nullptr);
    ock::bio::BdmCopyBatchContext temp;
    ock::bio::BResult tempResult = ock::bio::BIO_ERR;
    auto tempLease = MakeIoLease(URING_TEST_IO_LEN);
    ASSERT_NE(tempLease, nullptr);
    ASSERT_EQ(temp.EnqueueDiskToTempThenCopy(diskSlice, tempSlice, &tempResult, tempLease), ock::bio::BIO_OK);
    EXPECT_FALSE(temp.Empty());
    ASSERT_EQ(temp.Submit(), ock::bio::BIO_OK);
    EXPECT_TRUE(temp.Empty());
    EXPECT_EQ(tempResult, ock::bio::BIO_OK);
    EXPECT_EQ(memcmp(writeBuffer, unalignedBuffer.data() + 1, URING_TEST_IO_LEN), 0);

    auto invalidDiskSlice = MakeIoSlice(BDM_INVALID_ID, URING_TEST_IO_LEN, ock::bio::FLOW_DISK);
    ASSERT_NE(invalidDiskSlice, nullptr);
    EXPECT_EQ(sliceOperator.CopySlot(writeSlice, invalidDiskSlice), ock::bio::BIO_DISK_IOERR);
    ock::bio::BdmCopyBatchContext failed;
    ock::bio::BResult failedResult = ock::bio::BIO_OK;
    auto failedLease = MakeIoLease(URING_TEST_IO_LEN);
    ASSERT_NE(failedLease, nullptr);
    ASSERT_EQ(failed.EnqueueDiskToTempThenCopy(invalidDiskSlice, tempSlice, &failedResult, failedLease),
              ock::bio::BIO_OK);
    EXPECT_NE(failed.Submit(), ock::bio::BIO_OK);
    EXPECT_NE(failedResult, ock::bio::BIO_OK);

    VerifyAlignedSlotAndRangeIo(createdId, chunkId);
    VerifyBatchScratchPoolHardLimitAndDrain(chunkId, writeBuffer);

    EXPECT_EQ(BdmFree(createdId, URING_TEST_CHUNK_LEN, chunkId), BDM_CODE_OK);
    EXPECT_EQ(BdmDestroy(createdId), BDM_CODE_OK);
    free(writeBuffer);
    free(readBuffer);
    VerifyVirtualDiskAttach();
    EXPECT_EQ(BdmExit(), BDM_CODE_OK);
}

TEST(TestDiskUring, ReadWriteAndBatchIo)
{
    if (getenv(URING_CHILD_ENV) != nullptr) {
        RunUringScenario();
        __gcov_dump();
        _exit(testing::Test::HasFailure() ? 1 : 0);
    }

    pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        if (setenv(URING_CHILD_ENV, "1", 1) != 0) {
            _exit(126);
        }
        execl("/proc/self/exe", "bio_test", "--gtest_filter=TestDiskUring.ReadWriteAndBatchIo", nullptr);
        _exit(127);
    }

    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

TEST(TestDiskUring, ReadWriteAndBatchIoSync)
{
    if (getenv(URING_CHILD_ENV) != nullptr) {
        RunUringScenario();
        __gcov_dump();
        _exit(testing::Test::HasFailure() ? 1 : 0);
    }

    pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        if (setenv(URING_CHILD_ENV, "1", 1) != 0 || setenv(FORCE_SYNC_ENV, "1", 1) != 0) {
            _exit(126);
        }
        execl("/proc/self/exe", "bio_test", "--gtest_filter=TestDiskUring.ReadWriteAndBatchIoSync", nullptr);
        _exit(127);
    }

    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}
