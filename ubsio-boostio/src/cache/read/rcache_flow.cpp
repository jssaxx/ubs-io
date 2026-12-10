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

#include "rcache_flow.h"
#include "bio_log.h"
#include "cache_flow.h"
#include "cm.h"
#include "flow_id_allocator.h"
#include "flow_manager.h"

using namespace ock::bio;

RCacheFlow::RCacheFlow() : mMetaFlow(nullptr), mDataFlow(nullptr) {}

RCacheFlow::~RCacheFlow()
{
    mMetaFlow = nullptr;
    mDataFlow = nullptr;
    mMetaFlowInstance = nullptr;
    mDataFlowInstance = nullptr;
}

FlowPtr &RCacheFlow::GetMetaFlow()
{
    return mMetaFlow;
}

FlowPtr &RCacheFlow::GetDataFlow()
{
    return mDataFlow;
}

FlowInstancePtr &RCacheFlow::GetMetaFlowInstance()
{
    return mMetaFlowInstance;
}

FlowInstancePtr &RCacheFlow::GetDataFlowInstance()
{
    return mDataFlowInstance;
}

namespace {
class RCacheSlot final : public WCacheSlice {
public:
    RCacheSlot(RCacheFlow *owner, uint64_t offset, uint64_t index, uint32_t length, std::vector<FlowAddr> &addrs)
        : WCacheSlice(owner->GetDataFlow()->GetFlowId(), offset, index, length, addrs,
                      owner->GetDataFlow()->GetFlowType()),
          mOwner(owner)
    {
    }
    ~RCacheSlot() override
    {
        mOwner->AbandonSlot(GetOffsetInFlow(), GetLength());
    }

private:
    RCacheFlowPtr mOwner;
};
} // namespace

BResult RCacheFlow::AllocateSlot(uint64_t len, WCacheSlicePtr &slice)
{
    slice = nullptr;
    WriteLocker<ReadWriteLock> lock(&mLock);
    uint64_t index;
    uint64_t offset = mDataFlowInstance->AllocOffset(len, index);
    std::vector<FlowAddr> addrs;
    BResult ret;
    try {
        ret = mDataFlow->GetSlotAddrs(offset, static_cast<uint32_t>(len), addrs);
        if (ret == BIO_OK) {
            mReservations.emplace(offset, 0);
            slice = new (std::nothrow) RCacheSlot(this, offset, index, static_cast<uint32_t>(len), addrs);
            if (slice == nullptr) {
                ret = BIO_ALLOC_FAIL;
            }
        }
    } catch (const std::bad_alloc &) {
        ret = BIO_ALLOC_FAIL;
    }
    if (ret != BIO_OK) {
        mReservations.erase(offset);
        mDataFlowInstance->RollbackOffset(len);
    } else if (slice->GetFlowType() == FLOW_MEMORY) {
        slice->ClearSlotPadding();
    }
    return ret;
}

void RCacheFlow::PublishSlot(uint64_t offset)
{
    WriteLocker<ReadWriteLock> lock(&mLock);
    mReservations.erase(offset);
}

void RCacheFlow::SkipAbandonedSlots()
{
    auto it = mReservations.begin();
    while (it != mReservations.end() && it->first == mDataTruncOffset && it->second != 0) {
        mDataTruncOffset = it->second;
        it = mReservations.erase(it);
    }
}

void RCacheFlow::AbandonSlot(uint64_t offset, uint32_t length)
{
    WriteLocker<ReadWriteLock> lock(&mLock);
    auto it = mReservations.find(offset);
    if (it == mReservations.end()) {
        return; // Published into the eviction queue.
    }
    const uint64_t end = offset + CacheSlotSize(length);
    if (end == mDataFlowInstance->GetOffset()) {
        mDataFlowInstance->RollbackOffset(length);
        mReservations.erase(it);
    } else {
        it->second = end;
        SkipAbandonedSlots();
    }
}

uint64_t RCacheFlow::GetDataTruncOffset()
{
    ReadLocker<ReadWriteLock> lock(&mLock);
    return mDataTruncOffset;
}

void RCacheFlow::UpdateDataTruncOffset(uint64_t offset, uint64_t length)
{
    WriteLocker<ReadWriteLock> lock(&mLock);
    mDataTruncOffset = offset + CacheSlotSize(static_cast<uint32_t>(length));
    SkipAbandonedSlots();
}

BResult RCacheFlow::Initialize(uint16_t ptId, uint16_t diskId, FlowType flowType, std::vector<uint64_t> flowIds)
{
    mPtId = ptId;
    mDiskId = diskId;

    if (UNLIKELY(flowIds.empty())) {
        LOG_ERROR("Generate pt id " << ptId << "flow ids failed.");
        return BIO_ERR;
    }

    mMetaFlow = FlowManager::Instance()->CreateObject(FLOW_META, flowType, flowIds[0], diskId);
    if (UNLIKELY(mMetaFlow == nullptr)) {
        LOG_ERROR("Create pt id " << ptId << " flow type " << flowType << " meta flow failed.");
        Destroy();
        return BIO_ERR;
    }

    LOG_DEBUG("RCache meta flowId:" << mMetaFlow->GetFlowId() << ", flowType:" << flowType << ", ptId:" << ptId << ".");

    mMetaFlowInstance = MakeRef<FlowInstance>(flowIds[0]);
    if (UNLIKELY(mMetaFlowInstance == nullptr)) {
        LOG_ERROR("Create pt id " << ptId << " flow type " << flowType << " flow instance failed.");
        Destroy();
        return BIO_ERR;
    }

    mDataFlow = FlowManager::Instance()->CreateObject(FLOW_DATA, flowType, flowIds[1], diskId);
    if (UNLIKELY(mDataFlow == nullptr)) {
        LOG_ERROR("Create pt id " << ptId << " flow type " << flowType << " data flow failed.");
        Destroy();
        return BIO_ERR;
    }

    LOG_DEBUG("RCache data flowId:" << mDataFlow->GetFlowId() << ", flowType:" << flowType << ", ptId:" << ptId << ".");

    mDataFlowInstance = MakeRef<FlowInstance>(flowIds[1]);
    if (UNLIKELY(mDataFlowInstance == nullptr)) {
        LOG_ERROR("Create pt id " << ptId << " flow type " << flowType << " flow instance failed.");
        Destroy();
        return BIO_ERR;
    }

    return BIO_OK;
}

void RCacheFlow::Destroy()
{
    if (mMetaFlow != nullptr) {
        mMetaFlow->Seal();
        FlowManager::Instance()->DestroyObject(mMetaFlow->GetFlowType(), mMetaFlow->GetFlowId());
        mMetaFlow = nullptr;
    }

    if (mDataFlow != nullptr) {
        mDataFlow->Seal();
        FlowManager::Instance()->DestroyObject(mDataFlow->GetFlowType(), mDataFlow->GetFlowId());
        mDataFlow = nullptr;
    }
}
