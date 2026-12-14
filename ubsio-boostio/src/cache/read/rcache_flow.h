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

#ifndef BOOSTIO_RCACHE_FLOW_H
#define BOOSTIO_RCACHE_FLOW_H

#include <cstdint>
#include <map>
#include "bio_ref.h"
#include "cache_slice.h"
#include "flow.h"
#include "flow_instance.h"

namespace ock {
namespace bio {
class RCacheFlow {
public:
    RCacheFlow();

    ~RCacheFlow();

    BResult Initialize(uint16_t ptId, uint16_t diskId, FlowType flowType, std::vector<uint64_t> flowIds);

    void Destroy();

    FlowPtr &GetMetaFlow();

    FlowPtr &GetDataFlow();

    FlowInstancePtr &GetMetaFlowInstance();

    FlowInstancePtr &GetDataFlowInstance();

    inline uint64_t GetMetaTruncOffset()
    {
        return mMetaTruncOffset;
    }

    inline void AddMetaTruncOffset(uint64_t len)
    {
        if (UINT64_MAX - mMetaTruncOffset < len) {
            return;
        }
        mMetaTruncOffset += len;
    }

    uint64_t GetDataTruncOffset();
    void UpdateDataTruncOffset(uint64_t offset, uint64_t len);
    BResult AllocateSlot(uint64_t len, WCacheSlicePtr &slice);
    void PublishSlot(uint64_t offset);
    void AbandonSlot(uint64_t offset, uint32_t length);

    DEFINE_REF_COUNT_FUNCTIONS
private:
    uint16_t mPtId = 0;
    uint16_t mDiskId = 0;

    FlowPtr mMetaFlow = nullptr;
    FlowInstancePtr mMetaFlowInstance = nullptr;
    uint64_t mMetaTruncOffset = 0;

    FlowPtr mDataFlow = nullptr;
    FlowInstancePtr mDataFlowInstance = nullptr;
    uint64_t mDataTruncOffset = 0;
    std::atomic<uint64_t> mindexInFlow{0};

    void SkipAbandonedSlots();
    // Zero denotes a live reservation. An abandoned entry stores its exclusive end.
    std::map<uint64_t, uint64_t> mReservations;
    ReadWriteLock mLock;

    DEFINE_REF_COUNT_VARIABLE
};

using RCacheFlowPtr = Ref<RCacheFlow>;
} // namespace bio
} // namespace ock

#endif // BOOSTIO_RCACHE_FLOW_H
