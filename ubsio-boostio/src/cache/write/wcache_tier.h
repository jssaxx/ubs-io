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

#ifndef BOOSTIO_WCACHE_TIER_H
#define BOOSTIO_WCACHE_TIER_H

#include "bio_err.h"
#include "bio_lock.h"
#include "cache_def.h"
#include "cache_slice.h"
#include "cache_slice_operator.h"
#include "flow.h"

namespace ock {
namespace bio {
// Older sectors leave the last four bytes before offset zeroed.
constexpr uint32_t WFLOW_SESSION_MAGIC = 0x53494431; // SID1

struct WFlowSliceMeta {
    char key[MAX_KEY_SIZE];
    char reserved[NO_512 - NO_32 - MAX_KEY_SIZE - sizeof(uint32_t) * 2 - UBSIO_KV_MAX_SESSION_BYTES];
    uint32_t sessionLen;
    char sessionId[UBSIO_KV_MAX_SESSION_BYTES];
    uint32_t sessionMagic;
    uint64_t offset;
    uint64_t length;
    uint64_t magic;
    uint64_t hasEvict;
};

static_assert(sizeof(WFlowSliceMeta) == CACHE_SLOT_ALIGNMENT, "WCache metadata must fit one sector");

struct WFlowCompactSliceMeta {
    char key[MAX_KEY_SIZE];
};

enum WCacheTierType
{
    WCACHE_MEMORY,
    WCACHE_DISK,
    MAX_WCACHE_TIER,
};

struct WFlowMetaDataSlice {
    WCacheSlicePtr metaSlice;
    WCacheSlicePtr dataSlice;
};

class WFlowTruncateCursor {
public:
    explicit WFlowTruncateCursor(uint64_t preTruncateSliceIndex = 0) : mPreTruncateSliceIndex(preTruncateSliceIndex) {}

    WCacheSlicePtr GetTruncateSlice(const WCacheSlicePtr &slice);

    WCacheSlicePtr GetTruncateSlice(const WCacheSlicePtr &slice, uint64_t &preTruncateSliceIndex);

    void MarkEvictedIndex(uint64_t indexInFlow);

    uint64_t GetPreTruncateSliceIndex();

    void SetGlobMinTruncateIndex(uint64_t globMinTruncateIndex);

    bool IsEmptyEvictSlices();

    void SetIsNormal(bool isNormal);

    DEFINE_REF_COUNT_FUNCTIONS;

private:
    uint64_t mPreTruncateSliceIndex = 0;
    uint64_t mGlobTruncateIndex = NO_MAX_VALUE64;
    bool mIsNormal = true;

    std::mutex mEvictedSliceListLock;
    std::set<WCacheSlicePtr, WCacheSliceCmp> mEvictedSlices;
    std::set<uint64_t> mEvictedIndexes;
    DEFINE_REF_COUNT_VARIABLE;
};
using WFlowTruncateCursorPtr = Ref<WFlowTruncateCursor>;

class WCacheTier {
public:
    BResult Init(WCacheTierType cacheTier, uint64_t flowId, uint16_t diskId, bool useCompactMeta = false);

    BResult Write(const Key &key, const WCacheSlicePtr &slice, const SliceReader &sliceReader,
                  WCacheSliceRefPtr &destSliceRef);

    void AddEvictQueue(WCacheSliceRefPtr sliceRef);

    void RetryEvictQueue(WCacheSliceRefPtr sliceRef);

    void DelEvictQueue(WCacheSliceRefPtr sliceRef);

    BResult GetMetaSlice(uint64_t indexInFlow, WCacheSlicePtr &slice);

    BResult GetDataSlice(const SliceKey &sliceKey, WCacheSlicePtr &slice, bool existingOnly = false);

    BResult GetMetaDataSlice(uint64_t indexInFlow, uint64_t offset, uint64_t length, WFlowMetaDataSlice &metaDataSlice);

    uint64_t GetMetaVirCapacity();

    uint64_t GetMetaEvictOffset();

    uint64_t GetDataCapacity();

    uint64_t GetDataVirCapacity();

    uint64_t GetDataEvictOffset();

    BResult Seal();

    void Destroy();

    BResult ReleaseFaultedResources();

    BResult Evict(const WCacheSlicePtr &slice);

    void MarkEvictedIndex(uint64_t indexInFlow);

    bool IsEmptyEvictSliceQueue();

    bool GetOldestEvictSequence(uint64_t &sequence);

    WCacheSliceRefPtr GetEvictSlice(uint64_t maxSequence = NO_MAX_VALUE64);

    bool IsEmptyCursorEvictSlices();

    void SetGlobMinTruncateIndex(uint64_t globMinTruncateIndex);

    void SetIsNormal(bool isNormal);

    uint64_t GetTruncateIndex();

    DEFINE_REF_COUNT_FUNCTIONS;

private:
    BResult ToFlowType(WCacheTierType tier, FlowType &flowType);
    static BResult GetSlice(const FlowPtr &flow, const SliceKey &sliceKey, WCacheSlicePtr &slice,
                            bool existingOnly = false);
    BResult GetSlice(const FlowPtr &flow, uint64_t offset, uint64_t index, uint64_t length, WCacheSlicePtr &slice,
                     bool existingOnly = false);

private:
    WCacheTierType type;
    FlowPtr mMetaFlow;
    FlowPtr mDataFlow;

    CacheSliceOperator mSliceOperator;
    WFlowTruncateCursorPtr mFlowTruncateCursor;

    SpinLock mEvictSliceQueueLock;
    std::list<WCacheSliceRefPtr> mEvictSliceQueue;
    uint64_t mMetaEntrySize{sizeof(WFlowSliceMeta)};
    bool mUseCompactMeta{false};

    DEFINE_REF_COUNT_VARIABLE;
};
using WCacheTierPtr = Ref<WCacheTier>;
} // namespace bio
} // namespace ock

#endif // BOOSTIO_WCACHE_TIER_H
