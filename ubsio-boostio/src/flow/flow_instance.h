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

#ifndef BOOSTIO_BIO_FLOW_INSTANCE_H
#define BOOSTIO_BIO_FLOW_INSTANCE_H

#include <atomic>
#include <memory>

#include "bio_ref.h"

namespace ock {
namespace bio {
/* One response may carry at most 16 chunk addresses (SLICE_ADDR_MAX_SIZE).
 * With the product segment size (4 MiB) that caps a single object at 64 MiB. */
constexpr uint64_t FLOW_ALLOC_CHUNK_SIZE = 4ULL << 20;
constexpr uint64_t FLOW_ALLOC_MAX_CHUNKS = 16;

class FlowInstance;
using FlowInstancePtr = Ref<FlowInstance>;
class FlowInstance {
public:
    FlowInstance(const uint64_t flowId, uint64_t version = 0, bool isDegrade = false)
        : mFlowId(flowId),
          mVersion(version),
          mIsDegrade(isDegrade),
          mIsNormal(true)
    {
    }

    FlowInstance() : mIsNormal(false) {}

    ~FlowInstance() = default;

    inline uint64_t FlowId() const
    {
        return mFlowId;
    }

    inline uint64_t Version() const
    {
        return mVersion;
    }

    inline bool IsDegrade() const
    {
        return mIsDegrade;
    }

    inline bool IsNormal() const
    {
        return mIsNormal.load();
    }

    inline void Update(uint64_t flowId, uint64_t version, bool isDegrade, uint64_t index, uint64_t offset)
    {
        mFlowId = flowId;
        mVersion = version;
        mIsDegrade = isDegrade;
        mIsNormal = true;
        mIndex = index;
        mOffset = offset;
    }

    inline uint64_t AllocOffset(uint64_t len, uint64_t &offset)
    {
        lock.Lock();
        offset = mIndex++;
        uint64_t outOffset = mOffset;
        /* Packing a large object right after one whose length is not chunk
         * aligned makes it span one extra chunk (e.g. 6 MiB + 64 MiB crosses
         * 17 chunks) and the server rejects the slice. Move such objects to
         * the next chunk boundary; the small gap is backed like any offset. */
        uint64_t firstChunk = outOffset / FLOW_ALLOC_CHUNK_SIZE;
        uint64_t lastChunk = (outOffset + len + FLOW_ALLOC_CHUNK_SIZE - 1) / FLOW_ALLOC_CHUNK_SIZE;
        if (lastChunk - firstChunk > FLOW_ALLOC_MAX_CHUNKS) {
            outOffset = ((outOffset + FLOW_ALLOC_CHUNK_SIZE - 1) / FLOW_ALLOC_CHUNK_SIZE) * FLOW_ALLOC_CHUNK_SIZE;
        }
        mOffset = outOffset + len;
        lock.UnLock();
        return outOffset;
    }

    inline void RollbackOffset(uint64_t len)
    {
        lock.Lock();
        mIndex--;
        mOffset -= len;
        lock.UnLock();
        return;
    }

    inline uint64_t GetOffset()
    {
        return mOffset;
    }

    inline uint64_t GetIndex()
    {
        return mIndex;
    }

    DEFINE_REF_COUNT_FUNCTIONS;

private:
    uint64_t mFlowId{0};
    uint64_t mVersion{0};
    bool mIsDegrade{false};
    std::atomic<bool> mIsNormal;
    uint64_t mIndex{0};
    uint64_t mOffset{0};
    SpinLock lock;

    DEFINE_REF_COUNT_VARIABLE;
};
} // namespace bio
} // namespace ock
#endif
