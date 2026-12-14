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

#include "cache_slice_operator.h"
#include <semaphore.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <memory>
#include <new>
#include <unordered_map>
#include <vector>
#include "bdm_core.h"
#include "bio_config_instance.h"
#include "bio_trace.h"
#include "bio_tracepoint_helper.h"

namespace ock {
namespace bio {
namespace {
constexpr uint32_t BDM_BATCH_READ_WINDOW_DEFAULT_KEYS = 128;
constexpr uint32_t BDM_BATCH_READ_WINDOW_PIPELINE_DEPTH = 4;
constexpr uint64_t BDM_BATCH_READ_WINDOW_MAX_BYTES = 1024ULL * 1024ULL * 1024ULL;
constexpr uint64_t BDM_BATCH_READ_MB = 1024ULL * 1024ULL;
constexpr uint64_t BDM_ID_SHIFT = 48UL;
constexpr uint64_t BDM_ID_MASK = 0xFFFFUL;
constexpr size_t BDM_BATCH_TEMP_ALIGN = CACHE_SLOT_ALIGNMENT;
constexpr size_t BDM_BATCH_TEMP_POOL_BUCKET_LIMIT = 128UL;
constexpr BResult BDM_BATCH_PENDING = BIO_INNER_RETRY;

struct BdmBatchContext;

using BdmEntryCompleteCallback = void (*)(void *context, uint32_t entryIndex, int32_t result);

struct BdmBatchRequest {
    BdmBatchRequest(uint64_t chunk, uint64_t off, void *buffer, uint64_t length)
        : chunkId(chunk),
          offset(off),
          buf(buffer),
          len(length)
    {
    }
    BdmBatchRequest(const BdmBatchRequest &) = delete;
    BdmBatchRequest &operator=(const BdmBatchRequest &) = delete;
    BdmBatchRequest(BdmBatchRequest &&other) noexcept
        : chunkId(other.chunkId),
          offset(other.offset),
          buf(other.buf),
          len(other.len),
          ioCtx(other.ioCtx),
          batch(other.batch),
          result(other.result.load(std::memory_order_relaxed)),
          done(other.done.load(std::memory_order_relaxed)),
          entryComplete(other.entryComplete),
          entryCompleteContext(other.entryCompleteContext),
          entryIndex(other.entryIndex)
    {
    }

    uint64_t chunkId;
    uint64_t offset;
    void *buf;
    uint64_t len;
    BdmIoCtx ioCtx = {};
    BdmBatchContext *batch = nullptr;
    std::atomic<int32_t> result{BDM_CODE_OK};
    std::atomic<bool> done{false};
    BdmEntryCompleteCallback entryComplete = nullptr;
    void *entryCompleteContext = nullptr;
    uint32_t entryIndex = 0;
};

struct BdmBatchContext {
    sem_t sem;
    std::atomic<uint32_t> pending{0};
    std::atomic<int32_t> result{BDM_CODE_OK};
    bool semInited = false;
};

void CompleteBdmBatchRequest(BdmBatchRequest *req, int32_t ret)
{
    if (req == nullptr || req->batch == nullptr || req->done.exchange(true)) {
        return;
    }

    req->result.store(ret, std::memory_order_relaxed);
    if (ret != BDM_CODE_OK) {
        int32_t expected = BDM_CODE_OK;
        req->batch->result.compare_exchange_strong(expected, ret);
    }
    if (req->entryComplete != nullptr) {
        req->entryComplete(req->entryCompleteContext, req->entryIndex, ret);
    }

    if (req->batch->pending.fetch_sub(1) == 1) {
        sem_post(&req->batch->sem);
    }
}

void BdmBatchCallback(void *ctx, int32_t ret)
{
    CompleteBdmBatchRequest(static_cast<BdmBatchRequest *>(ctx), ret);
}

BResult WaitBdmBatch(BdmBatchContext &batch)
{
    if (!batch.semInited) {
        return batch.result.load() == BDM_CODE_OK ? BIO_OK : BIO_DISK_IOERR;
    }

    while (true) {
        if (sem_wait(&batch.sem) == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        LOG_ERROR("Wait bdm batch semaphore failed.");
        return BIO_ERR;
    }

    return batch.result.load() == BDM_CODE_OK ? BIO_OK : BIO_DISK_IOERR;
}

uint32_t BdmBatchId(uint64_t chunkId)
{
    return static_cast<uint32_t>((chunkId >> BDM_ID_SHIFT) & BDM_ID_MASK);
}

uint32_t GetBdmBatchReadWindowKeys()
{
    uint32_t windowKeys = BioConfig::Instance()->GetDaemonConfig().bdmBatchReadWindowKeys;
    return windowKeys == 0 ? BDM_BATCH_READ_WINDOW_DEFAULT_KEYS : windowKeys;
}

uint64_t GetBdmBatchReadWindowBytes()
{
    uint64_t windowBytes =
        static_cast<uint64_t>(BioConfig::Instance()->GetDaemonConfig().bdmBatchReadWindowBytesMb) * BDM_BATCH_READ_MB;
    return windowBytes == 0 ? BDM_BATCH_READ_WINDOW_MAX_BYTES : windowBytes;
}

uint32_t GetBatchReadPipelineDepth()
{
    uint32_t pipelineDepth = BioConfig::Instance()->GetDaemonConfig().batchReadPipelineDepth;
    return pipelineDepth == 0 ? BDM_BATCH_READ_WINDOW_PIPELINE_DEPTH : pipelineDepth;
}

class BdmBatchTempBufferPool {
public:
    ~BdmBatchTempBufferPool()
    {
        std::lock_guard<std::mutex> lock(mLock);
        for (auto &bucket : mBuffers) {
            for (auto *buffer : bucket.second) {
                free(buffer);
            }
        }
    }

    char *Alloc(uint64_t len)
    {
        std::call_once(mInitFlag, [this]() { Init(); });
        uint64_t bucketSize = NormalizeSize(len);
        if (bucketSize == 0) {
            return nullptr;
        }

        {
            std::lock_guard<std::mutex> lock(mLock);
            auto &bucket = mBuffers[bucketSize];
            if (!bucket.empty()) {
                char *buffer = bucket.back();
                bucket.pop_back();
                mCachedBytes -= bucketSize;
                return buffer;
            }
        }

        {
            std::lock_guard<std::mutex> lock(mLock);
            mAllocatedBytes += bucketSize;
        }

        void *ptr = nullptr;
        if (posix_memalign(&ptr, BDM_BATCH_TEMP_ALIGN, bucketSize) != 0) {
            std::lock_guard<std::mutex> lock(mLock);
            mAllocatedBytes -= bucketSize;
            return nullptr;
        }
        return static_cast<char *>(ptr);
    }

    void Free(char *buffer, uint64_t len)
    {
        if (buffer == nullptr) {
            return;
        }
        std::call_once(mInitFlag, [this]() { Init(); });

        uint64_t bucketSize = NormalizeSize(len);
        if (bucketSize == 0) {
            free(buffer);
            return;
        }

        std::lock_guard<std::mutex> lock(mLock);
        auto &bucket = mBuffers[bucketSize];
        if ((mMaxCachedBytes == 0 && bucket.size() >= BDM_BATCH_TEMP_POOL_BUCKET_LIMIT) ||
            (mMaxCachedBytes != 0 && mCachedBytes + bucketSize > mMaxCachedBytes)) {
            free(buffer);
            mAllocatedBytes -= bucketSize;
            return;
        }
        bucket.emplace_back(buffer);
        mCachedBytes += bucketSize;
    }

    void Prewarm()
    {
        std::call_once(mInitFlag, [this]() { Init(); });
    }

private:
    void Init()
    {
        const auto &daemonConfig = BioConfig::Instance()->GetDaemonConfig();
        uint64_t configuredBytes = static_cast<uint64_t>(daemonConfig.bdmBatchReadTempPoolMb) * BDM_BATCH_READ_MB;
        if (configuredBytes == 0) {
            return;
        }

        mMaxCachedBytes = configuredBytes;
        uint64_t bufferSize = NormalizeSize(daemonConfig.segment);
        if (bufferSize == 0) {
            return;
        }

        uint64_t bufferCount = configuredBytes / bufferSize;
        uint64_t warmupCount = 0;
        for (uint64_t i = 0; i < bufferCount; i++) {
            void *ptr = nullptr;
            if (posix_memalign(&ptr, BDM_BATCH_TEMP_ALIGN, bufferSize) != 0) {
                break;
            }
            std::lock_guard<std::mutex> lock(mLock);
            mBuffers[bufferSize].emplace_back(static_cast<char *>(ptr));
            mCachedBytes += bufferSize;
            mAllocatedBytes += bufferSize;
            warmupCount++;
        }
        if (warmupCount != bufferCount) {
            LOG_WARN("Prewarm bdm batch temp buffer pool incomplete, expected:"
                     << bufferCount << ", actual:" << warmupCount << ", bufferSize:" << bufferSize << ".");
        }
    }

    static uint64_t NormalizeSize(uint64_t len)
    {
        if (len == 0 || len > UINT64_MAX - BDM_BATCH_TEMP_ALIGN + 1) {
            return 0;
        }
        return ((len + BDM_BATCH_TEMP_ALIGN - 1) / BDM_BATCH_TEMP_ALIGN) * BDM_BATCH_TEMP_ALIGN;
    }

    std::mutex mLock;
    std::unordered_map<uint64_t, std::vector<char *>> mBuffers;
    std::once_flag mInitFlag;
    uint64_t mCachedBytes = 0;
    uint64_t mAllocatedBytes = 0;
    uint64_t mMaxCachedBytes = 0;
};

BdmBatchTempBufferPool &GetBdmBatchTempBufferPool()
{
    static BdmBatchTempBufferPool pool;
    return pool;
}

int32_t SubmitBdmBatchGroup(std::vector<BdmBatchRequest> &requests, const std::vector<uint32_t> &indices, bool isRead)
{
    if (indices.size() == 1 && BdmGetIoEngine() != BDM_IO_ENGINE_SYNC) {
        auto &request = requests[indices[0]];
        return isRead ? BdmReadAsync(request.chunkId, request.offset, request.buf, request.len, &request.ioCtx) :
                        BdmWriteAsync(request.chunkId, request.offset, request.buf, request.len, &request.ioCtx);
    }

    std::vector<BdmBatchIo> ios;
    ios.reserve(indices.size());
    for (uint32_t index : indices) {
        auto &request = requests[index];
        BdmBatchIo io = {request.chunkId, request.offset, request.buf, request.len, &request.ioCtx};
        ios.emplace_back(io);
    }
    return isRead ? BdmReadBatchAsync(ios.data(), static_cast<uint32_t>(ios.size())) :
                    BdmWriteBatchAsync(ios.data(), static_cast<uint32_t>(ios.size()));
}

BResult SubmitBdmBatchAsync(std::vector<BdmBatchRequest> &requests, bool isRead, BdmBatchContext &batch)
{
    if (requests.empty()) {
        return BIO_OK;
    }

    if (sem_init(&batch.sem, 0, 0) != 0) {
        LOG_ERROR("Init bdm batch semaphore failed.");
        return BIO_ERR;
    }
    batch.semInited = true;
    batch.pending.store(static_cast<uint32_t>(requests.size()));

    for (auto &request : requests) {
        request.batch = &batch;
        request.ioCtx.cb = BdmBatchCallback;
        request.ioCtx.ctx = &request;
    }

    std::unordered_map<uint32_t, std::vector<uint32_t>> groupedIndices;
    try {
        groupedIndices.reserve(requests.size());
        for (uint32_t i = 0; i < requests.size(); i++) {
            groupedIndices[BdmBatchId(requests[i].chunkId)].emplace_back(i);
        }
    } catch (const std::bad_alloc &) {
        for (auto &request : requests) {
            CompleteBdmBatchRequest(&request, BDM_CODE_ERR);
        }
        return BIO_ALLOC_FAIL;
    }

    BResult result = BIO_OK;
    for (const auto &group : groupedIndices) {
        int32_t ret;
        try {
            ret = SubmitBdmBatchGroup(requests, group.second, isRead);
        } catch (const std::bad_alloc &) {
            ret = BDM_CODE_ERR;
            result = BIO_ALLOC_FAIL;
        }
        if (ret != BDM_CODE_OK) {
            if (result == BIO_OK) {
                result = BIO_DISK_IOERR;
            }
            // Earlier groups may still own their buffers. Only this group failed to submit.
            for (uint32_t index : group.second) {
                CompleteBdmBatchRequest(&requests[index], ret);
            }
        }
    }
    return result;
}

BResult SubmitBdmBatch(std::vector<BdmBatchRequest> &requests, bool isRead)
{
    if (!isRead) {
        for (const auto &request : requests) {
            if ((request.offset | request.len) % CACHE_SLOT_ALIGNMENT != 0) {
                return BIO_INVALID_PARAM;
            }
        }
        if (requests.size() == 1 && BdmGetIoEngine() == BDM_IO_ENGINE_SYNC) {
            const auto &request = requests.front();
            return BdmWrite(request.chunkId, request.offset, request.buf, request.len) == BDM_CODE_OK ? BIO_OK :
                                                                                                        BIO_DISK_IOERR;
        }
    }
    BdmBatchContext batch;
    BResult submitRet = SubmitBdmBatchAsync(requests, isRead, batch);
    BResult waitRet = WaitBdmBatch(batch);
    if (batch.semInited) {
        sem_destroy(&batch.sem);
    }
    return submitRet == BIO_OK ? waitRet : submitRet;
}

void AppendDiskMemoryRequests(const SlicePtr &disk, const SlicePtr &memory, std::vector<BdmBatchRequest> &requests,
                              std::vector<uint32_t> *requestToEntry, uint32_t entryIndex, bool fullSlot = false)
{
    auto &diskAddrs = disk->GetAddrs();
    auto &memAddrs = memory->GetAddrs();
    auto diskIt = diskAddrs.begin();
    auto memIt = memAddrs.begin();
    uint64_t diskOffset = 0;
    uint64_t memOffset = 0;

    while (diskIt != diskAddrs.end() && memIt != memAddrs.end()) {
        uint64_t diskRemain = diskIt->chunkLen - diskOffset;
        uint64_t memRemain = memIt->chunkLen - memOffset;
        uint64_t len = diskRemain < memRemain ? diskRemain : memRemain;
        const bool last = fullSlot && diskIt + 1 == diskAddrs.end() && memIt + 1 == memAddrs.end();
        requests.emplace_back(diskIt->chunkId, diskIt->chunkOffset + diskOffset,
                              reinterpret_cast<void *>(memIt->chunkId + memIt->chunkOffset + memOffset),
                              last ? CacheSlotSize(static_cast<uint32_t>(len)) : len);
        if (requestToEntry != nullptr) {
            requestToEntry->emplace_back(entryIndex);
        }
        diskOffset += len;
        if (diskOffset == diskIt->chunkLen) {
            diskOffset = 0;
            diskIt++;
        }
        memOffset += len;
        if (memOffset == memIt->chunkLen) {
            memOffset = 0;
            memIt++;
        }
    }
}

uint64_t ScratchReadSize(const SlicePtr &from)
{
    uint64_t size = 0;
    for (const auto &addr : from->GetAddrs()) {
        size += DiskReadSpan(addr.chunkOffset, addr.chunkLen).size;
    }
    return size;
}

bool CanReadDirectly(const SlicePtr &from, const SlicePtr &to)
{
    for (const auto &addr : from->GetAddrs()) {
        if ((addr.chunkOffset | addr.chunkLen) % CACHE_SLOT_ALIGNMENT != 0) {
            return false;
        }
    }
    for (const auto &addr : to->GetAddrs()) {
        if (((addr.chunkId + addr.chunkOffset) | addr.chunkLen) % CACHE_SLOT_ALIGNMENT != 0) {
            return false;
        }
    }
    return true;
}

void AppendDiskToBufferRequests(const SlicePtr &from, char *to, std::vector<BdmBatchRequest> &requests,
                                std::vector<uint32_t> *requestToEntry, uint32_t entryIndex)
{
    for (const auto &addr : from->GetAddrs()) {
        DiskReadSpan span(addr.chunkOffset, addr.chunkLen);
        requests.emplace_back(addr.chunkId, span.start, to, span.size);
        if (requestToEntry != nullptr) {
            requestToEntry->emplace_back(entryIndex);
        }
        to += span.size;
    }
}

BResult CopyScratchData(const SlicePtr &from, const char *scratch, const SlicePtr &to)
{
    CacheSliceOperator op;
    uint64_t dstOffset = 0;
    const char *run = scratch;
    const char *end = scratch;
    // Full interior chunks are adjacent in scratch. Copy them together, splitting
    // only at sector padding between two logical fragments.
    for (const auto &addr : from->GetAddrs()) {
        DiskReadSpan span(addr.chunkOffset, addr.chunkLen);
        const char *data = scratch + span.prefix;
        if (data != end) {
            if (end != run) {
                const auto count = static_cast<uint32_t>(end - run);
                auto ret = op.Copy(run, dstOffset, count, to);
                if (ret != BIO_OK) {
                    return ret;
                }
                dstOffset += count;
            }
            run = data;
        }
        end = data + addr.chunkLen;
        scratch += span.size;
    }
    return op.Copy(run, dstOffset, static_cast<uint32_t>(end - run), to);
}

bool CanBatchDiskToTemp(const SlicePtr &from, const SlicePtr &to)
{
    return from != nullptr && to != nullptr && from->GetLength() == to->GetLength() &&
           from->GetFlowType() == FLOW_DISK && to->GetFlowType() == FLOW_MEMORY;
}

char *AllocBdmBatchTempBuffer(uint64_t len)
{
    return GetBdmBatchTempBufferPool().Alloc(len);
}

void FreeBdmBatchTempBuffer(char *buffer, uint64_t len)
{
    GetBdmBatchTempBufferPool().Free(buffer, len);
}

} // namespace

void PrewarmBdmBatchTempBufferPool()
{
    GetBdmBatchTempBufferPool().Prewarm();
}

char *AllocBatchReadScratchBuffer(uint64_t len)
{
    return GetBdmBatchTempBufferPool().Alloc(len);
}

void FreeBatchReadScratchBuffer(char *buffer, uint64_t len)
{
    GetBdmBatchTempBufferPool().Free(buffer, len);
}

bool CacheSliceOperator::CanBatchDiskToMemory(const SlicePtr &from, const SlicePtr &to)
{
    return Validate(from, to) && from->GetFlowType() == FLOW_DISK && to->GetFlowType() == FLOW_MEMORY &&
           !from->IsTheSameWith(to);
}

BdmCopyBatchContext::Entry::~Entry()
{
    if (tempBuf != nullptr && tempOwned) {
        FreeBdmBatchTempBuffer(tempBuf, tempLen);
        tempBuf = nullptr;
        tempLen = 0;
    }
    if (sliceRef != nullptr) {
        sliceRef->Release();
        sliceRef = nullptr;
    }
}

struct BdmCopyBatchContext::SubmittedBatch {
    ~SubmittedBatch()
    {
        if (batch.semInited) {
            sem_destroy(&batch.sem);
        }
        if (tempArena != nullptr) {
            FreeBdmBatchTempBuffer(tempArena, tempArenaLen);
            tempArena = nullptr;
            tempArenaLen = 0;
        }
    }

    BdmBatchContext batch;
    std::vector<Entry> entries;
    std::vector<BdmBatchRequest> requests;
    std::vector<uint32_t> requestToEntry;
    std::vector<uint8_t> entryFailed;
    BResult submitRet = BIO_OK;
    BResult waitRet = BIO_OK;
    bool ioCompleted = false;
    bool resultCopied = false;
    char *tempArena = nullptr;
    uint64_t tempArenaLen = 0;
    BdmCopyBatchContext *owner = nullptr;
    std::unique_ptr<std::atomic<uint32_t>[]> entryPendingRequests;
    std::unique_ptr<std::atomic<int32_t>[]> entryIoResults;
    std::atomic<uint32_t> pendingPipelineEntries{0};
    std::atomic<int32_t> pipelineResult{BIO_OK};
    std::mutex copyMutex;
    std::condition_variable copyCv;
    std::deque<uint32_t> readyCopyEntries;
    uint32_t activeCopyDrainers = 0;
    uint32_t maxCopyDrainers = 0;
    bool copyPipelineEnabled = false;
};

BdmCopyBatchContext::BdmCopyBatchContext(const ExecutorServicePtr &copyExecutor) : mCopyExecutor(copyExecutor)
{
    try {
        mEntries.reserve(GetBdmBatchReadWindowKeys());
    } catch (const std::bad_alloc &) {
        LOG_WARN("Reserve bdm batch entries failed.");
    }
}
BdmCopyBatchContext::~BdmCopyBatchContext() = default;

BResult BdmCopyBatchContext::EnqueueDiskToMemory(const SlicePtr &from, const SlicePtr &to, BResult *result,
                                                 WCacheSliceRefPtr &sliceRef)
{
    if (!CacheSliceOperator::CanBatchDiskToMemory(from, to) || sliceRef == nullptr) {
        return BIO_INVALID_PARAM;
    }

    Entry entry(from, to, result, std::move(sliceRef), !CanReadDirectly(from, to));
    return EnqueueEntry(std::move(entry), from->GetLength());
}

BResult BdmCopyBatchContext::EnqueueDiskToTempThenCopy(const SlicePtr &from, const SlicePtr &to, BResult *result,
                                                       WCacheSliceRefPtr &sliceRef)
{
    if (!CanBatchDiskToTemp(from, to) || sliceRef == nullptr) {
        return BIO_INVALID_PARAM;
    }

    Entry entry(from, to, result, std::move(sliceRef), true);
    return EnqueueEntry(std::move(entry), from->GetLength());
}

BResult BdmCopyBatchContext::EnqueueEntry(Entry &&entry, uint64_t entryLen)
{
    auto flushPending = [this]() {
        if (mEntries.empty()) {
            return;
        }
        mReadyWindows.emplace_back();
        mReadyWindows.back().swap(mEntries);
        mPendingBytes = 0;
    };

    try {
        std::lock_guard<std::mutex> lock(mLock);
        uint32_t windowMaxKeys = GetBdmBatchReadWindowKeys();
        uint64_t windowMaxBytes = GetBdmBatchReadWindowBytes();
        if (!mEntries.empty() && (mEntries.size() >= windowMaxKeys || mPendingBytes + entryLen > windowMaxBytes)) {
            flushPending();
        }

        mEntries.emplace_back(std::move(entry));
        if (mEntries.back().result != nullptr) {
            *mEntries.back().result = BDM_BATCH_PENDING;
        }
        mPendingBytes += entryLen;

        if (mEntries.size() >= windowMaxKeys || mPendingBytes >= windowMaxBytes) {
            flushPending();
        }
    } catch (const std::bad_alloc &) {
        return BIO_ALLOC_FAIL;
    }

    return BIO_OK;
}

void BdmCopyBatchContext::SubmitWindow(std::vector<Entry> &window)
{
    if (window.empty()) {
        return;
    }

    uint32_t pipelineDepth = GetBatchReadPipelineDepth();
    std::unique_ptr<SubmittedBatch> waitBatch;
    try {
        std::lock_guard<std::mutex> lock(mLock);
        mSubmitted.reserve(pipelineDepth);
        if (mSubmitted.size() >= pipelineDepth) {
            waitBatch = std::move(mSubmitted.front());
            mSubmitted.erase(mSubmitted.begin());
        }
    } catch (const std::bad_alloc &) {
        int32_t expected = BIO_OK;
        mResult.compare_exchange_strong(expected, BIO_ALLOC_FAIL);
        MarkPendingEntriesFailed(window, BIO_ALLOC_FAIL);
        return;
    }
    if (waitBatch != nullptr) {
        BIO_TRACE_START(BDM_TRACE_READ_BATCH_PIPELINE_WAIT);
        BResult ret = WaitSubmittedIo(*waitBatch);
        BIO_TRACE_END(BDM_TRACE_READ_BATCH_PIPELINE_WAIT, ret);
        if (ret != BIO_OK) {
            int32_t expected = BIO_OK;
            mResult.compare_exchange_strong(expected, ret);
        }
    }

    auto batch = SubmitEntriesAsync(window);
    if (batch == nullptr) {
        int32_t expected = BIO_OK;
        mResult.compare_exchange_strong(expected, BIO_ALLOC_FAIL);
        MarkPendingEntriesFailed(window, BIO_ALLOC_FAIL);
        if (waitBatch != nullptr) {
            WaitAndRecord(*waitBatch, false);
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mLock);
        mSubmitted.emplace_back(std::move(batch));
    }

    if (waitBatch != nullptr) {
        WaitAndRecord(*waitBatch, false);
    }
}

void BdmCopyBatchContext::MarkPendingEntriesFailed(std::vector<Entry> &entryList, BResult result)
{
    for (auto &entry : entryList) {
        if (entry.result != nullptr && *entry.result == BDM_BATCH_PENDING) {
            *entry.result = result;
        }
    }
}

std::unique_ptr<BdmCopyBatchContext::SubmittedBatch> BdmCopyBatchContext::SubmitEntriesAsync(
    std::vector<Entry> &entries)
{
    std::unique_ptr<SubmittedBatch> submitted;
    try {
        submitted.reset(new SubmittedBatch());
        submitted->entries.swap(entries);
    } catch (const std::bad_alloc &) {
        return nullptr;
    }

    auto &submittedEntries = submitted->entries;
    auto &requests = submitted->requests;
    auto &requestToEntry = submitted->requestToEntry;
    if (submittedEntries.empty()) {
        return submitted;
    }

    BIO_TRACE_START(BDM_TRACE_READ_BATCH_WINDOW_BUILD);
    uint64_t requestCount = 0;
    for (const auto &entry : submittedEntries) {
        requestCount += entry.from->GetAddrs().size() + entry.to->GetAddrs().size();
    }

    try {
        submitted->entryFailed.assign(submittedEntries.size(), 0);
        requests.reserve(requestCount);
        requestToEntry.reserve(requestCount);
        uint64_t tempArenaOffset = 0;
        for (auto &entry : submittedEntries) {
            if (!entry.useTemp || !CanBatchDiskToTemp(entry.from, entry.to)) {
                continue;
            }
            entry.tempLen = ScratchReadSize(entry.from);
            if (entry.tempLen == 0 || tempArenaOffset > UINT64_MAX - entry.tempLen) {
                tempArenaOffset = 0;
                break;
            }
            tempArenaOffset += entry.tempLen;
        }
        if (tempArenaOffset != 0) {
            submitted->tempArena = AllocBdmBatchTempBuffer(tempArenaOffset);
            if (submitted->tempArena != nullptr) {
                submitted->tempArenaLen = tempArenaOffset;
            }
        }
        tempArenaOffset = 0;
        for (uint32_t i = 0; i < submittedEntries.size(); i++) {
            if (submittedEntries[i].useTemp) {
                if (!CanBatchDiskToTemp(submittedEntries[i].from, submittedEntries[i].to)) {
                    if (submittedEntries[i].result != nullptr) {
                        *submittedEntries[i].result = BIO_INVALID_PARAM;
                    }
                    submitted->submitRet = BIO_INVALID_PARAM;
                    continue;
                }
                if (submittedEntries[i].tempLen == 0) {
                    submittedEntries[i].tempLen = ScratchReadSize(submittedEntries[i].from);
                }
                if (submitted->tempArena != nullptr) {
                    submittedEntries[i].tempBuf = submitted->tempArena + tempArenaOffset;
                    submittedEntries[i].tempOwned = false;
                    tempArenaOffset += submittedEntries[i].tempLen;
                } else {
                    submittedEntries[i].tempBuf = AllocBdmBatchTempBuffer(submittedEntries[i].tempLen);
                }
                if (submittedEntries[i].tempBuf == nullptr) {
                    if (submittedEntries[i].result != nullptr) {
                        *submittedEntries[i].result = BIO_ALLOC_FAIL;
                    }
                    submitted->submitRet = BIO_ALLOC_FAIL;
                    continue;
                }
                AppendDiskToBufferRequests(submittedEntries[i].from, submittedEntries[i].tempBuf, requests,
                                           &requestToEntry, i);
                continue;
            }
            if (!CacheSliceOperator::CanBatchDiskToMemory(submittedEntries[i].from, submittedEntries[i].to)) {
                if (submittedEntries[i].result != nullptr) {
                    *submittedEntries[i].result = BIO_INVALID_PARAM;
                }
                submitted->submitRet = BIO_INVALID_PARAM;
                continue;
            }
            AppendDiskMemoryRequests(submittedEntries[i].from, submittedEntries[i].to, requests, &requestToEntry, i);
        }
    } catch (const std::bad_alloc &) {
        submitted->submitRet = BIO_ALLOC_FAIL;
        requests.clear();
        requestToEntry.clear();
        BIO_TRACE_END(BDM_TRACE_READ_BATCH_WINDOW_BUILD, submitted->submitRet);
        return submitted;
    }
    BIO_TRACE_END(BDM_TRACE_READ_BATCH_WINDOW_BUILD, submitted->submitRet);

    if (requests.empty()) {
        return submitted;
    }

    (void)PrepareCopyPipeline(*submitted);

    BIO_TRACE_START(BDM_TRACE_READ_BATCH_SUBMIT);
    BResult ret = SubmitBdmBatchAsync(requests, true, submitted->batch);
    BIO_TRACE_END(BDM_TRACE_READ_BATCH_SUBMIT, ret);
    if (ret != BIO_OK) {
        submitted->submitRet = ret;
    }
    return submitted;
}

bool BdmCopyBatchContext::PrepareCopyPipeline(SubmittedBatch &batch)
{
    if (mCopyExecutor == nullptr || batch.entries.empty() || batch.requests.empty()) {
        return false;
    }

    std::unique_ptr<uint32_t[]> requestCounts(new (std::nothrow) uint32_t[batch.entries.size()]());
    batch.entryPendingRequests.reset(new (std::nothrow) std::atomic<uint32_t>[batch.entries.size()]);
    batch.entryIoResults.reset(new (std::nothrow) std::atomic<int32_t>[batch.entries.size()]);
    if (requestCounts == nullptr || batch.entryPendingRequests == nullptr || batch.entryIoResults == nullptr) {
        batch.entryPendingRequests.reset();
        batch.entryIoResults.reset();
        return false;
    }

    for (uint32_t entryIndex : batch.requestToEntry) {
        if (UNLIKELY(entryIndex >= batch.entries.size())) {
            batch.entryPendingRequests.reset();
            batch.entryIoResults.reset();
            return false;
        }
        ++requestCounts[entryIndex];
    }

    uint32_t pendingEntries = 0;
    for (uint32_t i = 0; i < batch.entries.size(); ++i) {
        batch.entryPendingRequests[i].store(requestCounts[i], std::memory_order_relaxed);
        batch.entryIoResults[i].store(BDM_CODE_OK, std::memory_order_relaxed);
        if (requestCounts[i] != 0 &&
            (batch.entries[i].result == nullptr || *batch.entries[i].result == BDM_BATCH_PENDING)) {
            ++pendingEntries;
        }
    }
    if (pendingEntries == 0) {
        return false;
    }

    batch.owner = this;
    batch.pendingPipelineEntries.store(pendingEntries, std::memory_order_relaxed);
    uint32_t configuredDrainers = BioConfig::Instance()->GetDaemonConfig().batchReadCopyWorkers;
    batch.maxCopyDrainers = std::min<uint32_t>(configuredDrainers, pendingEntries);
    for (uint32_t i = 0; i < batch.requests.size(); ++i) {
        batch.requests[i].entryComplete = OnPipelineRequestComplete;
        batch.requests[i].entryCompleteContext = &batch;
        batch.requests[i].entryIndex = batch.requestToEntry[i];
    }
    batch.copyPipelineEnabled = true;
    return true;
}

void BdmCopyBatchContext::OnPipelineRequestComplete(void *context, uint32_t entryIndex, int32_t result)
{
    auto *batch = static_cast<SubmittedBatch *>(context);
    if (UNLIKELY(batch == nullptr || batch->owner == nullptr || entryIndex >= batch->entries.size())) {
        return;
    }

    if (result != BDM_CODE_OK) {
        int32_t expected = BDM_CODE_OK;
        batch->entryIoResults[entryIndex].compare_exchange_strong(expected, result);
    }
    if (batch->entryPendingRequests[entryIndex].fetch_sub(1) != 1) {
        return;
    }
    int32_t ioResult = batch->entryIoResults[entryIndex].load(std::memory_order_relaxed);
    batch->owner->QueuePipelineCopy(*batch, entryIndex, ioResult);
}

void BdmCopyBatchContext::QueuePipelineCopy(SubmittedBatch &batch, uint32_t entryIndex, int32_t ioResult)
{
    if (ioResult != BDM_CODE_OK) {
        CompletePipelineEntry(batch, entryIndex, BIO_DISK_IOERR);
        return;
    }
    if (batch.entries[entryIndex].tempBuf == nullptr) {
        CompletePipelineEntry(batch, entryIndex, BIO_OK);
        return;
    }

    bool startDrainer = false;
    {
        std::lock_guard<std::mutex> lock(batch.copyMutex);
        batch.readyCopyEntries.emplace_back(entryIndex);
        if (batch.activeCopyDrainers < batch.maxCopyDrainers) {
            ++batch.activeCopyDrainers;
            startDrainer = true;
        }
    }
    if (!startDrainer) {
        return;
    }

    auto task = [this, &batch]() {
        DrainPipelineCopies(batch);
    };
    if (!mCopyExecutor->Execute(task)) {
        DrainPipelineCopies(batch);
    }
}

void BdmCopyBatchContext::DrainPipelineCopies(SubmittedBatch &batch)
{
    while (true) {
        uint32_t entryIndex = 0;
        {
            std::lock_guard<std::mutex> lock(batch.copyMutex);
            if (batch.readyCopyEntries.empty()) {
                --batch.activeCopyDrainers;
                batch.copyCv.notify_all();
                return;
            }
            entryIndex = batch.readyCopyEntries.front();
            batch.readyCopyEntries.pop_front();
        }
        BResult ret = CopyScratchEntry(batch, entryIndex);
        CompletePipelineEntry(batch, entryIndex, ret);
    }
}

void BdmCopyBatchContext::CompletePipelineEntry(SubmittedBatch &batch, uint32_t entryIndex, BResult result)
{
    auto &entry = batch.entries[entryIndex];
    if (result != BIO_OK) {
        int32_t expected = BIO_OK;
        batch.pipelineResult.compare_exchange_strong(expected, result);
        if (entry.result != nullptr) {
            *entry.result = result;
        }
    } else if (entry.result != nullptr && *entry.result == BDM_BATCH_PENDING) {
        *entry.result = BIO_OK;
    }
    if (batch.pendingPipelineEntries.fetch_sub(1) == 1) {
        batch.copyCv.notify_all();
    }
}

BResult BdmCopyBatchContext::WaitPipelineCopies(SubmittedBatch &batch)
{
    std::unique_lock<std::mutex> lock(batch.copyMutex);
    batch.copyCv.wait(lock, [&batch]() {
        return batch.pendingPipelineEntries.load() == 0 && batch.activeCopyDrainers == 0 &&
               batch.readyCopyEntries.empty();
    });
    return batch.pipelineResult.load();
}

BResult BdmCopyBatchContext::WaitSubmittedIo(SubmittedBatch &batch)
{
    if (batch.ioCompleted) {
        return batch.waitRet;
    }

    BResult ret = batch.submitRet;
    if (!batch.requests.empty()) {
        BIO_TRACE_START(BDM_TRACE_READ_BATCH_WAIT);
        BResult waitRet = WaitBdmBatch(batch.batch);
        BIO_TRACE_END(BDM_TRACE_READ_BATCH_WAIT, waitRet);
        if (ret == BIO_OK) {
            ret = waitRet;
        }
    }

    BIO_TRACE_START(BDM_TRACE_READ_BATCH_RESULT_SCAN);
    bool hasRequestFailure = false;
    for (uint32_t i = 0; i < batch.requests.size(); i++) {
        if (batch.requests[i].result.load(std::memory_order_relaxed) == BDM_CODE_OK) {
            continue;
        }
        hasRequestFailure = true;
        ret = BIO_DISK_IOERR;
        uint32_t entryIndex = batch.requestToEntry[i];
        if (entryIndex < batch.entryFailed.size()) {
            batch.entryFailed[entryIndex] = 1;
        }
        if (entryIndex < batch.entries.size() && batch.entries[entryIndex].result != nullptr) {
            *batch.entries[entryIndex].result = BIO_DISK_IOERR;
        }
    }
    if (ret != BIO_OK && !hasRequestFailure) {
        for (auto &entry : batch.entries) {
            if (entry.result != nullptr && (*entry.result == BDM_BATCH_PENDING || *entry.result == BIO_OK)) {
                *entry.result = ret;
            }
        }
    }

    BIO_TRACE_END(BDM_TRACE_READ_BATCH_RESULT_SCAN, ret);
    batch.waitRet = ret;
    batch.ioCompleted = true;
    return ret;
}

BResult BdmCopyBatchContext::CopySubmittedResult(SubmittedBatch &batch, bool parallelCopyEnabled)
{
    if (batch.resultCopied) {
        return batch.waitRet;
    }

    BResult ret = WaitSubmittedIo(batch);
    BIO_TRACE_START(BDM_TRACE_READ_BATCH_SCRATCH_COPY_FLUSH);
    BResult copyRet = batch.copyPipelineEnabled ? WaitPipelineCopies(batch) :
                                                  CopyScratchEntries(batch, parallelCopyEnabled);
    BIO_TRACE_END(BDM_TRACE_READ_BATCH_SCRATCH_COPY_FLUSH, copyRet);
    if (ret == BIO_OK) {
        ret = copyRet;
    }
    for (auto &entry : batch.entries) {
        if (entry.result == nullptr || *entry.result != BDM_BATCH_PENDING) {
            continue;
        }
        *entry.result = BIO_OK;
    }
    batch.waitRet = ret;
    batch.resultCopied = true;
    return ret;
}

BResult BdmCopyBatchContext::CopyScratchEntry(SubmittedBatch &batch, uint32_t entryIndex)
{
    if (entryIndex >= batch.entries.size()) {
        return BIO_INVALID_PARAM;
    }
    auto &entry = batch.entries[entryIndex];
    if (entry.tempBuf == nullptr || (entry.result != nullptr && *entry.result != BDM_BATCH_PENDING)) {
        return BIO_OK;
    }
    if (entryIndex < batch.entryFailed.size() && batch.entryFailed[entryIndex] != 0) {
        return BIO_OK;
    }

    BIO_TRACE_START(BDM_TRACE_READ_BATCH_SCRATCH_COPY);
    BResult ret = CopyScratchData(entry.from, entry.tempBuf, entry.to);
    BIO_TRACE_END(BDM_TRACE_READ_BATCH_SCRATCH_COPY, ret);
    if (ret != BIO_OK && entry.result != nullptr) {
        *entry.result = ret;
    }
    return ret;
}

BResult BdmCopyBatchContext::CopyScratchEntries(SubmittedBatch &batch, bool parallelCopyEnabled)
{
    std::vector<uint32_t> entryIndices;
    try {
        entryIndices.reserve(batch.entries.size());
        for (uint32_t i = 0; i < batch.entries.size(); ++i) {
            auto &entry = batch.entries[i];
            if (entry.tempBuf != nullptr && (entry.result == nullptr || *entry.result == BDM_BATCH_PENDING) &&
                (i >= batch.entryFailed.size() || batch.entryFailed[i] == 0)) {
                entryIndices.emplace_back(i);
            }
        }
    } catch (const std::bad_alloc &) {
        LOG_ERROR("Allocate scratch copy entry indexes failed, entry count:" << batch.entries.size() << ".");
        for (auto &entry : batch.entries) {
            if (entry.result != nullptr && *entry.result == BDM_BATCH_PENDING && entry.tempBuf != nullptr) {
                *entry.result = BIO_ALLOC_FAIL;
            }
        }
        return BIO_ALLOC_FAIL;
    }

    if (entryIndices.size() < 2 || mCopyExecutor == nullptr || !parallelCopyEnabled) {
        BResult ret = BIO_OK;
        for (uint32_t entryIndex : entryIndices) {
            BResult copyRet = CopyScratchEntry(batch, entryIndex);
            if (copyRet != BIO_OK) {
                ret = copyRet;
            }
        }
        return ret;
    }
    return CopyScratchEntriesParallel(batch, entryIndices);
}

BResult BdmCopyBatchContext::CopyScratchEntriesParallel(SubmittedBatch &batch,
                                                        const std::vector<uint32_t> &entryIndices)
{
    std::mutex waitMutex;
    std::condition_variable waitCv;
    uint32_t pending = static_cast<uint32_t>(entryIndices.size());
    BResult result = BIO_OK;
    auto copyEntry = [&batch, &waitMutex, &waitCv, &pending, &result](uint32_t entryIndex) {
        BResult ret = CopyScratchEntry(batch, entryIndex);
        {
            std::lock_guard<std::mutex> lock(waitMutex);
            if (ret != BIO_OK && result == BIO_OK) {
                result = ret;
            }
            --pending;
        }
        waitCv.notify_one();
    };

    for (uint32_t entryIndex : entryIndices) {
        uint64_t queueStartNs = ock::utils::Monotonic::TimeNs();
        BIO_TRACE_ASYNC_BEGIN(BDM_TRACE_READ_BATCH_SCRATCH_COPY_QUEUE);
        auto task = [copyEntry, entryIndex, queueStartNs]() {
            BIO_TRACE_ASYNC_END(BDM_TRACE_READ_BATCH_SCRATCH_COPY_QUEUE, BIO_OK, queueStartNs);
            copyEntry(entryIndex);
        };
        if (!mCopyExecutor->Execute(task)) {
            BIO_TRACE_ASYNC_END(BDM_TRACE_READ_BATCH_SCRATCH_COPY_QUEUE, BIO_OK, queueStartNs);
            copyEntry(entryIndex);
        }
    }
    std::unique_lock<std::mutex> lock(waitMutex);
    waitCv.wait(lock, [&pending]() { return pending == 0; });
    return result;
}

BResult BdmCopyBatchContext::WaitSubmittedBatch(SubmittedBatch &batch)
{
    BResult ret = WaitSubmittedIo(batch);
    BResult copyRet = CopySubmittedResult(batch, false);
    return ret == BIO_OK ? copyRet : ret;
}

void BdmCopyBatchContext::WaitAndRecord(SubmittedBatch &batch, bool parallelCopyEnabled)
{
    BResult ret = CopySubmittedResult(batch, parallelCopyEnabled);
    if (ret != BIO_OK) {
        int32_t expected = BIO_OK;
        mResult.compare_exchange_strong(expected, ret);
    }
}

BResult BdmCopyBatchContext::Submit()
{
    std::vector<Entry> entries;
    std::vector<std::vector<Entry>> readyWindows;
    std::vector<std::unique_ptr<SubmittedBatch>> submitted;
    {
        std::lock_guard<std::mutex> lock(mLock);
        entries.swap(mEntries);
        readyWindows.swap(mReadyWindows);
        mPendingBytes = 0;
    }

    for (auto &window : readyWindows) {
        SubmitWindow(window);
    }
    if (!entries.empty()) {
        SubmitWindow(entries);
    }

    {
        std::lock_guard<std::mutex> lock(mLock);
        submitted.swap(mSubmitted);
    }
    BIO_TRACE_START(BDM_TRACE_READ_BATCH_FINAL_WAIT);
    for (auto &batch : submitted) {
        WaitAndRecord(*batch, true);
    }
    BResult ret = mResult.load();
    BIO_TRACE_END(BDM_TRACE_READ_BATCH_FINAL_WAIT, ret);
    return ret;
}

bool BdmCopyBatchContext::Empty() const
{
    std::lock_guard<std::mutex> lock(mLock);
    return mEntries.empty() && mReadyWindows.empty() && mSubmitted.empty();
}

BResult CacheSliceOperator::Copy(const SlicePtr &from, const SlicePtr &to)
{
    ChkTrueNot(Validate(from, to), BIO_INVALID_PARAM);

    // have some address, don't need copy.
    if (from->IsTheSameWith(to)) {
        return BIO_OK;
    }

    if (from->GetFlowType() == FLOW_DISK) {
        if (to->GetFlowType() == FLOW_DISK) {
            // copy from disk to disk.
            return CopyFromDiskToDisk(from, to);
        }
        // copy from disk to memory.
        return CopyFromDiskToMemory(from, to);
    }

    if (to->GetFlowType() == FLOW_DISK) {
        // copy from memory to disk.
        return CopyFromMemoryToDisk(from, to);
    }
    // copy from memory to memory.
    return CopyFromMemoryToMemory(from, to);
}

BResult CacheSliceOperator::Copy(const char *from, const SlicePtr &to)
{
    ChkTrueNot(Validate(to), BIO_INVALID_PARAM);
    ChkTrueNot(from != nullptr, BIO_INVALID_PARAM);
    BResult ret = BIO_INNER_ERR;

    if (to->GetFlowType() == FLOW_MEMORY) {
        auto &toAddrs = to->GetAddrs();
        uint64_t offset = 0;
        for (auto toAddr : toAddrs) {
            BIO_TP_START(SLICE_OPERATOR_FLOW_MEMORY, &ret, BIO_ERR);
            ret = memcpy_s(reinterpret_cast<void *>(toAddr.chunkId + toAddr.chunkOffset), toAddr.chunkLen,
                           reinterpret_cast<void *>(const_cast<char *>(from + offset)), toAddr.chunkLen);
            BIO_TP_END;
            ChkTrue(ret == BIO_OK, ret, "Failed to copy data, length:" << toAddr.chunkLen);
            offset += toAddr.chunkLen;
        }
        return BIO_OK;
    } else {
        auto &toAddrs = to->GetAddrs();
        uint64_t offset = 0;
        std::vector<BdmBatchRequest> requests;
        requests.reserve(toAddrs.size());
        for (auto toAddr : toAddrs) {
            requests.emplace_back(toAddr.chunkId, toAddr.chunkOffset,
                                  reinterpret_cast<void *>(const_cast<char *>(from + offset)), toAddr.chunkLen);
            offset += toAddr.chunkLen;
        }
        BIO_TRACE_START(BDM_TRACE_WRITE_SYNC);
        ret = SubmitBdmBatch(requests, false);
        BIO_TRACE_END(BDM_TRACE_WRITE_SYNC, ret);
        ChkTrue(ret == BIO_OK, ret, "Failed to copy length:" << to->GetLength());
        return BIO_OK;
    }
}

BResult CacheSliceOperator::Copy(const char *from, uint64_t start, uint32_t len, const SlicePtr &to)
{
    ChkTrueNot(Validate(to), BIO_INVALID_PARAM);
    ChkTrueNot(from != nullptr, BIO_INVALID_PARAM);
    ChkTrueNot(to->GetFlowType() == FLOW_MEMORY, BIO_INVALID_PARAM);

    auto &toAddrs = to->GetAddrs();
    uint64_t offset1 = start;
    uint64_t offset2 = 0;
    uint32_t len1 = len;
    uint64_t offset = 0;
    for (auto toAddr : toAddrs) {
        if (offset + toAddr.chunkLen <= offset1) {
            offset += toAddr.chunkLen;
            continue;
        }
        uint64_t boff = offset1 - offset;
        uint64_t blen = toAddr.chunkLen - boff;
        blen = (len1 > blen) ? blen : len1;
        if (blen == 0) {
            break;
        }
        len1 -= blen;
        int32_t ret = BIO_INNER_ERR;
        BIO_TP_START(SLICE_OPERATOR_4_FLOW_MEMORY, &ret, BIO_ERR);
        ret = memcpy_s(reinterpret_cast<void *>(toAddr.chunkId + toAddr.chunkOffset + boff), blen,
                       reinterpret_cast<void *>(const_cast<char *>(from + offset2)), blen);
        BIO_TP_END;
        ChkTrue(ret == BIO_OK, ret, "Failed to copy data, length:" << blen << ".");
        offset += toAddr.chunkLen;
        offset1 = offset;
        offset2 += blen;
    }
    return BIO_OK;
}

BResult CacheSliceOperator::Copy(const SlicePtr &from, char *to, uint32_t toLen)
{
    ChkTrueNot(Validate(from), BIO_INVALID_PARAM);
    ChkTrueNot(to != nullptr, BIO_INVALID_PARAM);
    ChkTrueNot(toLen != 0, BIO_INVALID_PARAM);
    BResult ret = BIO_INNER_ERR;
    uint64_t cpyLength = toLen;

    if (from->GetFlowType() == FLOW_MEMORY) {
        auto &fromAddrs = from->GetAddrs();
        uint64_t offset = 0;
        for (auto fromAddr : fromAddrs) {
            BIO_TP_START(SLICE_OPERATOR_2_FLOW_MEMORY, &ret, BIO_ERR);
            ret = memcpy_s(reinterpret_cast<void *>(const_cast<char *>(to + offset)), cpyLength,
                           reinterpret_cast<void *>(fromAddr.chunkId + fromAddr.chunkOffset), fromAddr.chunkLen);
            BIO_TP_END;
            ChkTrue(ret == BIO_OK, ret, "Failed to copy data, length:" << fromAddr.chunkLen << ".");
            offset += fromAddr.chunkLen;
            cpyLength -= fromAddr.chunkLen;
        }
        return BIO_OK;
    } else {
        ChkTrueNot(toLen >= from->GetLength(), BIO_INVALID_PARAM);
        std::vector<FlowAddr> addrs{{reinterpret_cast<uint64_t>(to), 0, from->GetLength()}};
        auto dest = MakeRef<Slice>(from->GetLength(), addrs);
        ChkTrueNot(dest != nullptr, BIO_ALLOC_FAIL);
        return CopyFromDiskToMemory(from, dest);
    }
}

BResult CacheSliceOperator::GetSliceFromSliceIO(SlicePtr &partialSlice, const SlicePtr &wholeSlice, uint64_t offset,
                                                uint64_t length)
{
    ChkTrueNot(Validate(wholeSlice), BIO_INVALID_PARAM);
    std::vector<FlowAddr> flowAddr;
    std::vector<FlowAddr> addrVec = wholeSlice->GetAddrs();
    uint64_t totalLength = length;
    for (auto addr : addrVec) {
        if (offset >= addr.chunkLen) {
            offset -= addr.chunkLen;
            continue;
        }

        uint64_t size = addr.chunkLen;
        uint32_t chunkOffset = addr.chunkOffset;
        uint32_t chunkLen = addr.chunkLen;
        if (offset != 0) {
            chunkOffset += offset;
            chunkLen = length > chunkLen - offset ? chunkLen - offset : length;
            offset = 0;
        } else {
            chunkLen = length > chunkLen ? chunkLen : length;
        }
        flowAddr.emplace_back(addr.chunkId, chunkOffset, chunkLen);
        length -= chunkLen;
        if (length == 0) {
            break;
        }
    }
    partialSlice = MakeRef<Slice>(totalLength, flowAddr, wholeSlice->GetFlowType());
    if (UNLIKELY(partialSlice == nullptr)) {
        LOG_ERROR("Alloc slice memory for read cache failed.");
        return BIO_ERR;
    }
    return BIO_OK;
}

bool CacheSliceOperator::Validate(const SlicePtr &from, const SlicePtr &to)
{
    ChkTrueNot(from != nullptr, false);
    ChkTrueNot(to != nullptr, false);

    ChkTrue(from->GetLength() == to->GetLength(), false,
            "Failed to validate slices, src slice length:" << from->GetLength()
                                                           << " dst slice length:" << to->GetLength());

    return true;
}

bool CacheSliceOperator::Validate(const SlicePtr &slice)
{
    ChkTrueNot(slice != nullptr, false);
    return true;
}

BResult CacheSliceOperator::CopyFromDiskToDisk(const SlicePtr &from, const SlicePtr &to)
{
    LOG_ERROR("don't support copy from disk to disk.");
    return BIO_ERR;
}

BResult CacheSliceOperator::CopyFromDiskToMemory(const SlicePtr &from, const SlicePtr &to, bool fullSlot)
{
    std::vector<BdmBatchRequest> requests;
    requests.reserve(from->GetAddrs().size() + to->GetAddrs().size());
    uint64_t scratchSize = 0;
    char *scratch = nullptr;
    if (fullSlot || CanReadDirectly(from, to)) {
        AppendDiskMemoryRequests(from, to, requests, nullptr, 0, fullSlot);
    } else {
        scratchSize = ScratchReadSize(from);
        scratch = AllocBatchReadScratchBuffer(scratchSize);
        ChkTrueNot(scratch != nullptr, BIO_ALLOC_FAIL);
        AppendDiskToBufferRequests(from, scratch, requests, nullptr, 0);
    }
    BIO_TRACE_START(BDM_TRACE_READ_SYNC);
    BResult ret = SubmitBdmBatch(requests, true);
    if (scratch != nullptr) {
        if (ret == BIO_OK) {
            ret = CopyScratchData(from, scratch, to);
        }
        FreeBatchReadScratchBuffer(scratch, scratchSize);
    }
    BIO_TRACE_END(BDM_TRACE_READ_SYNC, ret);
    ChkTrue(ret == BIO_OK, ret, "Failed to copy data from disk to memory by length:" << from->GetLength() << ".");
    return BIO_OK;
}

BResult CacheSliceOperator::CopySlot(const SlicePtr &from, const SlicePtr &to)
{
    ChkTrueNot(Validate(from, to), BIO_INVALID_PARAM);
    if (from->GetFlowType() == FLOW_DISK) {
        ChkTrueNot(to->GetFlowType() == FLOW_MEMORY, BIO_INVALID_PARAM);
        return CopyFromDiskToMemory(from, to, true);
    }
    if (to->GetFlowType() == FLOW_DISK) {
        return CopyFromMemoryToDisk(from, to, true);
    }
    auto ret = CopyFromMemoryToMemory(from, to);
    if (ret == BIO_OK) {
        to->ClearSlotPadding();
    }
    return ret;
}

BResult CacheSliceOperator::CopyFromMemoryToDisk(const SlicePtr &from, const SlicePtr &to, bool fullSlot)
{
    std::vector<BdmBatchRequest> requests;
    requests.reserve(from->GetAddrs().size() + to->GetAddrs().size());
    AppendDiskMemoryRequests(to, from, requests, nullptr, 0, fullSlot);
    BIO_TRACE_START(BDM_TRACE_WRITE_SYNC);
    auto ret = SubmitBdmBatch(requests, false);
    BIO_TRACE_END(BDM_TRACE_WRITE_SYNC, ret);
    ChkTrue(ret == BIO_OK, ret, "Failed to copy data from memory to disk by length:" << to->GetLength() << ".");
    return BIO_OK;
}

BResult CacheSliceOperator::CopyFromMemoryToMemory(const SlicePtr &from, const SlicePtr &to)
{
    ChkTrueNot(from != nullptr, false);
    ChkTrueNot(to != nullptr, false);
    BResult ret = BIO_INNER_ERR;
    auto &fromAddrs = from->GetAddrs();
    auto &toAddrs = to->GetAddrs();
    auto fromIt = fromAddrs.begin();
    auto toIt = toAddrs.begin();
    uint64_t fromOffset = 0;
    uint64_t toOffset = 0;
    uint64_t len = 0;

    while (fromIt != fromAddrs.end() && toIt != toAddrs.end()) {
        len = MinLen(fromIt->chunkLen - fromOffset, toIt->chunkLen - toOffset);
        BIO_TP_START(SLICE_COPY_MEMORY2MEMORY_ERR, &ret, BIO_ERR);
        BIO_TRACE_START(WCACHE_TRACE_GET_MEMORY_COPY);
        ret = memcpy_s(reinterpret_cast<void *>(toIt->chunkId + toIt->chunkOffset + toOffset), len,
                       reinterpret_cast<void *>(fromIt->chunkId + fromIt->chunkOffset + fromOffset), len);
        BIO_TRACE_END(WCACHE_TRACE_GET_MEMORY_COPY, ret);
        BIO_TP_END;
        ChkTrue(ret == BIO_OK, ret, "Failed to copy data, length:" << len << ".");
        fromOffset += len;
        if (fromOffset == fromIt->chunkLen) {
            fromOffset = 0;
            fromIt++;
        }
        toOffset += len;
        if (toOffset == toIt->chunkLen) {
            toOffset = 0;
            toIt++;
        }
    }

    return BIO_OK;
}

inline uint64_t CacheSliceOperator::MinLen(uint64_t from, uint64_t to)
{
    return (from < to) ? from : to;
}
} // namespace bio
} // namespace ock
