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

#ifndef BOOSTIO_BIO_FLOW_H
#define BOOSTIO_BIO_FLOW_H

#include <semaphore.h>
#include <atomic>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <vector>

#include "bio_err.h"
#include "bio_lock.h"
#include "bio_log.h"
#include "bio_ref.h"
#include "flow_type.h"
#include "slice.h"

namespace ock {
namespace bio {
struct IoHoldCtx {
    uint64_t needOffset;
    sem_t sem;
    int32_t ret;
};

class FlowManager;

class Flow;
using FlowPtr = Ref<Flow>;
class Flow {
public:
    Flow(FlowRole role, FlowType type, uint64_t flowId, uint32_t mediaId, uint64_t chunkSize, uint64_t preLoadSize)
        : mRole(role),
          mType(type),
          mFlowId(flowId),
          mMediaId(mediaId),
          mChunkSize(chunkSize),
          mPreLoadSize(preLoadSize)
    {
    }
    ~Flow() = default;

    BResult GetAddrByOffset(uint64_t offset, uint32_t len, std::vector<FlowAddr> &flowAddr);
    // Resolve an allocated range without advancing the write position or scheduling allocation.
    BResult GetExistingAddrByOffset(uint64_t offset, uint32_t len, std::vector<FlowAddr> &flowAddr);

    BResult ValidateAndPreloadRange(uint64_t offset, uint32_t len);

    BResult BuildFlowAddrs(uint64_t offset, uint32_t len, std::vector<FlowAddr> &flowAddr);

    BResult GetSlotAddrs(uint64_t offset, uint32_t length, std::vector<FlowAddr> &addrs, bool existingOnly = false);

    BResult TruncateOffset(uint64_t offset);

    BResult Seal();

    inline FlowType GetFlowType()
    {
        return mType;
    }

    inline uint64_t GetFlowId()
    {
        return mFlowId;
    }

    inline uint64_t GetValidLen()
    {
        return mWrittenOffset - mTruncateOffset;
    }

    inline uint64_t GetTotalLen()
    {
        return mPreLoadOffset - mTruncateOffset;
    }

    inline uint64_t GetTruncateOffset()
    {
        return mTruncateOffset;
    }

    uint64_t GetAllocatedLen();

    inline void SetWrittenOffset(uint64_t writtenOffset)
    {
        mWrittenOffset = writtenOffset;
        return;
    }

    inline uint32_t GetMediaId()
    {
        return mMediaId;
    }

    DEFINE_REF_COUNT_FUNCTIONS;

private:
    BResult RecoverChunk(uint64_t offset, uint64_t chunkId);
    BResult RecoverCheck();
    void PreLoadHandle();
    void PreLoadSchedule();
    void HoldClean(uint64_t realOffset, int32_t ret, bool preLoadFlag);
    // The caller holds mLock for writing throughout the preload completion decision.
    void HoldCleanLocked(uint64_t realOffset, int32_t ret, bool preLoadFlag);
    BResult HoldWait(uint64_t offset);

private:
    FlowRole mRole;
    FlowType mType;
    uint64_t mFlowId;
    uint32_t mMediaId;
    uint64_t mChunkSize;
    uint64_t mPreLoadSize;

    ReadWriteLock mLock;

    std::vector<uint64_t> mChunkList;

    std::atomic<bool> mSealed{false};

    std::atomic<uint64_t> mTruncateOffset{0};
    std::atomic<uint64_t> mWrittenOffset{0};
    std::atomic<uint64_t> mPreLoadOffset{0};

    bool mPreLoadFlag{false};
    std::list<IoHoldCtx *> mHoldList;

    std::map<uint64_t, uint64_t> mRecoverList;
    friend class FlowManager;

    DEFINE_REF_COUNT_VARIABLE;
};
} // namespace bio
} // namespace ock
#endif
