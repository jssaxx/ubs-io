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

#ifndef BOOSTIO_CACHE_SLICE_OPERATOR_H
#define BOOSTIO_CACHE_SLICE_OPERATOR_H

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include "bio_execution.h"
#include "cache_slice.h"
#include "slice_operator.h"

namespace ock {
namespace bio {
struct BatchReadScratchPoolStats {
    uint64_t cachedBytes = 0;
    uint64_t allocatedBytes = 0;
    uint64_t hardLimitBytes = 0;
    uint64_t cachedBlocks = 0;
    uint64_t evictCount = 0;
    uint64_t waitCount = 0;
    uint64_t limitFailCount = 0;
};

void PrewarmBdmBatchTempBufferPool();
char *AllocBatchReadScratchBuffer(uint64_t len);
char *TryAllocBatchReadScratchBuffer(uint64_t len);
void FreeBatchReadScratchBuffer(char *buffer, uint64_t len);
BatchReadScratchPoolStats GetBatchReadScratchPoolStats();
#ifdef DEBUG_UT
bool ResetBatchReadScratchPoolForTest(uint64_t limitBytes, uint64_t waitTimeoutMs = 500);
#endif

class BdmCopyBatchContext {
public:
    explicit BdmCopyBatchContext(const ExecutorServicePtr &copyExecutor = nullptr);
    ~BdmCopyBatchContext();
    BResult EnqueueDiskToMemory(const SlicePtr &from, const SlicePtr &to, BResult *result, WCacheSliceRefPtr &sliceRef);
    BResult EnqueueDiskToTempThenCopy(const SlicePtr &from, const SlicePtr &to, BResult *result,
                                      WCacheSliceRefPtr &sliceRef);
    BResult Submit();
    bool Empty() const;

private:
    struct SubmittedBatch;

    struct Entry {
        Entry(const SlicePtr &src, const SlicePtr &dst, BResult *keyResult, WCacheSliceRefPtr &&lease, bool tempRead,
              uint64_t scratchLen = 0)
            : from(src),
              to(dst),
              result(keyResult),
              sliceRef(std::move(lease)),
              useTemp(tempRead),
              tempLen(scratchLen)
        {
        }
        Entry(const Entry &) = delete;
        Entry &operator=(const Entry &) = delete;
        Entry(Entry &&other) noexcept
            : from(std::move(other.from)),
              to(std::move(other.to)),
              result(other.result),
              sliceRef(std::move(other.sliceRef)),
              useTemp(other.useTemp),
              tempBuf(other.tempBuf),
              tempLen(other.tempLen),
              tempOwned(other.tempOwned)
        {
            other.result = nullptr;
            other.useTemp = false;
            other.tempBuf = nullptr;
            other.tempLen = 0;
            other.tempOwned = true;
        }
        Entry &operator=(Entry &&) = delete;
        ~Entry();

        SlicePtr from;
        SlicePtr to;
        BResult *result;
        WCacheSliceRefPtr sliceRef;
        bool useTemp = false;
        char *tempBuf = nullptr;
        uint64_t tempLen = 0;
        bool tempOwned = true;
    };

    BResult EnqueueEntry(Entry &&entry, uint64_t entryLen);
    void SubmitWindow(std::vector<Entry> &window);
    std::unique_ptr<SubmittedBatch> SubmitEntriesAsync(std::vector<Entry> &entries, bool allowWait,
                                                       bool &poolExhausted);
    static void MarkPendingEntriesFailed(std::vector<Entry> &entryList, BResult result);
    void WaitAndRecord(SubmittedBatch &batch, bool parallelCopyEnabled);
    bool PrepareCopyPipeline(SubmittedBatch &batch);
    static void OnPipelineRequestComplete(void *context, uint32_t entryIndex, int32_t result);
    void QueuePipelineCopy(SubmittedBatch &batch, uint32_t entryIndex, int32_t ioResult);
    void DrainPipelineCopies(SubmittedBatch &batch);
    void CompletePipelineEntry(SubmittedBatch &batch, uint32_t entryIndex, BResult result);
    BResult WaitPipelineCopies(SubmittedBatch &batch);
    BResult WaitSubmittedIo(SubmittedBatch &batch);
    BResult CopySubmittedResult(SubmittedBatch &batch, bool parallelCopyEnabled);
    BResult CopyScratchEntries(SubmittedBatch &batch, bool parallelCopyEnabled);
    BResult CopyScratchEntriesParallel(SubmittedBatch &batch, const std::vector<uint32_t> &entryIndices);
    static BResult CopyScratchEntry(SubmittedBatch &batch, uint32_t entryIndex);
    BResult WaitSubmittedBatch(SubmittedBatch &batch);

    mutable std::mutex mLock;
    std::vector<Entry> mEntries;
    std::vector<std::vector<Entry>> mReadyWindows;
    std::vector<std::unique_ptr<SubmittedBatch>> mSubmitted;
    ExecutorServicePtr mCopyExecutor;
    uint64_t mPendingBytes = 0;
    uint64_t mPendingTempBytes = 0;
    std::atomic<int32_t> mResult{BIO_OK};
};

class CacheSliceOperator : public SliceOperator {
public:
    BResult Copy(const SlicePtr &from, const SlicePtr &to) override;
    BResult Copy(const char *from, const SlicePtr &to) override;
    BResult Copy(const SlicePtr &from, char *to, uint32_t toLen) override;
    BResult Copy(const char *from, uint64_t start, uint32_t len, const SlicePtr &to) override;
    BResult GetSliceFromSliceIO(SlicePtr &partialSlice, const SlicePtr &wholeSlice, uint64_t offset,
                                uint64_t length) override;
    // Both arguments describe complete cache slots with initialized tail padding.
    static BResult CopySlot(const SlicePtr &from, const SlicePtr &to);
    static bool CanBatchDiskToMemory(const SlicePtr &from, const SlicePtr &to);

private:
    static bool Validate(const SlicePtr &from, const SlicePtr &to);
    static bool Validate(const SlicePtr &slice);
    static BResult CopyFromDiskToDisk(const SlicePtr &from, const SlicePtr &to);
    static BResult CopyFromDiskToMemory(const SlicePtr &from, const SlicePtr &to, bool fullSlot = false);
    static BResult CopyFromMemoryToDisk(const SlicePtr &from, const SlicePtr &to, bool fullSlot = false);
    static BResult CopyFromMemoryToMemory(const SlicePtr &from, const SlicePtr &to);
    static uint64_t MinLen(uint64_t from, uint64_t to);
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_CACHE_SLICE_OPERATOR_H
