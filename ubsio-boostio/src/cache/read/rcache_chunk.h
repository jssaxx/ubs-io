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

#ifndef BOOSTIO_RCACHE_CHUNK_H
#define BOOSTIO_RCACHE_CHUNK_H

#include <cstdint>
#include <new>
#include "bio_ref.h"
#include "cache_def.h"
#include "flow.h"

namespace ock {
namespace bio {
enum RCacheTierType
{
    READ_CACHE_TIER_MEM = 0,
    READ_CACHE_TIER_DISK = 1,
    READ_CACHE_TIER_BUTT
};

enum RCacheTrunkListType
{
    RCACHE_TRUNK_LIST_TYPE_TRUNCATE = 0,
    RCACHE_TRUNK_LIST_TYPE_BUTT
};

struct RCacheValue {
    uint64_t indexInFlow;
    uint64_t flowOffset;
    uint64_t length;

    RCacheValue(uint64_t index, uint64_t offset, uint64_t len) : indexInFlow(index), flowOffset(offset), length(len) {}

    inline std::string ToString() const
    {
        std::ostringstream oss;
        oss << ", indexInFlow " << indexInFlow << ", flowOffset " << flowOffset << ", length " << length;
        return oss.str();
    }
};

class RCacheChunk;
using RCacheChunkPtr = Ref<RCacheChunk>;

class RCacheChunk {
public:
    RCacheChunk(Key key, RCacheValue &value) : mKey(key), mValue(value), mTierType(READ_CACHE_TIER_BUTT), mState(0) {}

    ~RCacheChunk() = default;

    RCacheChunkPtr prev[RCACHE_TRUNK_LIST_TYPE_BUTT] = {nullptr};
    RCacheChunkPtr next[RCACHE_TRUNK_LIST_TYPE_BUTT] = {nullptr};

    inline Key GetKey()
    {
        return mKey;
    }

    inline RCacheValue &GetValue()
    {
        return mValue;
    }

    inline RCacheTierType GetTierType() const
    {
        return mTierType;
    }

    inline void SetTierType(RCacheTierType type)
    {
        mTierType = type;
    }

    inline void SetValue(RCacheValue value)
    {
        mValue = value;
    }

    inline uint64_t GetState() const
    {
        return mState;
    }

    inline void SetState(uint64_t state)
    {
        mState = state;
    }

    std::mutex lock;

    inline std::string ToString()
    {
        std::ostringstream oss;
        oss << "chunk info, key " << mKey << ", tier " << mTierType << mValue.ToString();
        return oss.str();
    }

    inline void SetDataCrc(uint32_t crc)
    {
        mDataCrc = crc;
    }

    inline uint32_t GetDataCrc() const
    {
        return mDataCrc;
    }

    DEFINE_REF_COUNT_FUNCTIONS
private:
    uint32_t mDataCrc = 0;
    Key mKey;
    RCacheValue mValue;
    RCacheTierType mTierType;
    uint64_t mState = 0;

    DEFINE_REF_COUNT_VARIABLE
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_RCACHE_CHUNK_H
