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

#ifndef BOOSTIO_FILESYSTEM_H
#define BOOSTIO_FILESYSTEM_H

#include <string>
#include <unordered_map>

#include "bio_c.h"
#include "bio_err.h"
#include "bio_ref.h"

#ifndef UBSIO_KV_OBJECT_METADATA_DEFINED
#define UBSIO_KV_OBJECT_METADATA_DEFINED
typedef struct {
    uint64_t size;
    uint32_t sessionLen;
    char sessionId[UBSIO_KV_MAX_SESSION_BYTES];
    int32_t result;
} UbsioKvObjectStat;

typedef struct {
    const char *key;
    const void *value;
    uint64_t size;
    const char *sessionId;
    uint32_t sessionLen;
    int32_t result;
} UbsioKvObjectPut;
#endif

namespace ock {
namespace bio {
constexpr uint64_t IO_MAX_LEN = (1UL << 32UL);
class FileSystem {
public:
    struct ObjStat {
        uint64_t size;
        time_t time;
    };

    virtual BResult Init() = 0;

    virtual void Stop() = 0;

    virtual BResult Put(const char *key, const char *value, const size_t len) = 0;

    virtual BResult Get(const char *key, char *value, const size_t len, const uint64_t off) = 0;

    virtual BResult GetWithRealLen(const char *key, char *value, const size_t len, const uint64_t off, size_t &realLen)
    {
        BResult ret = Get(key, value, len, off);
        realLen = ret == BIO_OK ? len : 0;
        return ret;
    }

    virtual BResult Delete(const char *key) = 0;

    virtual BResult Exist(const char *key)
    {
        ObjStat objStat{};
        return Stat(key, objStat);
    }

    virtual BResult Stat(const char *key, ObjStat &objStat) = 0;

    virtual BResult List(const char *prefix, std::unordered_map<std::string, ObjStat> &objStat) = 0;

    virtual BResult PutWithSession(const UbsioKvObjectPut &request)
    {
        if (request.size > SIZE_MAX) {
            return BIO_INVALID_PARAM;
        }
        return Put(request.key, static_cast<const char *>(request.value), static_cast<size_t>(request.size));
    }

    virtual BResult StatWithSession(const char *key, UbsioKvObjectStat &info)
    {
        ObjStat status{};
        info = {};
        const BResult ret = Stat(key, status);
        info.result = ret;
        info.size = status.size;
        return ret;
    }

protected:
    bool mInited{false};
};
} // namespace bio
} // namespace ock
#endif // BOOSTIO_FILESYSTEM_H
