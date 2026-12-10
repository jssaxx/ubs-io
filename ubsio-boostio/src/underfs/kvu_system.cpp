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

#include "kvu_system.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

#include "bio_err.h"
#include "bio_log.h"
#include "kvu/kvu_internal.h"
#include "underfs_config.h"

namespace ock {
namespace bio {
namespace {
/* List 调用方 1000 条封顶（UBSIO 侧事实） */
constexpr size_t KVU_LIST_CAP = 1000;
/* 单个设备 KV 的值上限：与 IO_MAX_LEN / SNIA max_value_len 对齐。
 * 超过该长度的用户对象按 4 MiB 分片存储，元数据记录总长与原 key，读时按偏移组装。 */
constexpr uint64_t KVU_CHUNK_UNIT = IO_MAX_LEN;
/* 内部键命名空间：以 0x01 开头（用户 key 为可打印 C 字符串，不会与之冲突） */
constexpr char KVU_INTERNAL_TAG = '\x01';
constexpr char KVU_META_TAG = 'm';
constexpr char KVU_CHUNK_TAG = 'c';
constexpr size_t KVU_META_FIXED = 16; /* u64 totalLen + u32 chunkSize + u32 keyLen */

struct ObjMeta {
    uint64_t totalLen{0};
    uint32_t chunkSize{0};
    uint64_t mtime{0};
    std::string userKey;
};

struct KvListBridgeCtx {
    UfsKvListCb cb{nullptr};
    void *user{nullptr};
};

uint64_t Fnv1a64(const char *key)
{
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(key); *p != '\0'; ++p) {
        h ^= static_cast<uint64_t>(*p);
        h *= 1099511628211ULL;
    }
    return h;
}

std::string MakeInternalKey(char tag, uint64_t hash, uint32_t index, bool withIndex)
{
    char tail[64] = {0};
    if (withIndex) {
        (void)std::snprintf(tail, sizeof(tail), "%016llx%08x",
            static_cast<unsigned long long>(hash), index);
    } else {
        (void)std::snprintf(tail, sizeof(tail), "%016llx", static_cast<unsigned long long>(hash));
    }
    std::string key;
    key.push_back(KVU_INTERNAL_TAG);
    key.push_back(tag);
    key += tail;
    return key;
}

std::string MakeMetaKey(const char *key)
{
    return MakeInternalKey(KVU_META_TAG, Fnv1a64(key), 0, false);
}

std::string MakeChunkKey(const char *key, uint32_t index)
{
    return MakeInternalKey(KVU_CHUNK_TAG, Fnv1a64(key), index, true);
}

std::vector<char> BuildMeta(uint64_t totalLen, uint32_t chunkSize, const char *key, size_t keyLen)
{
    std::vector<char> buf(KVU_META_FIXED + keyLen);
    uint32_t klen = static_cast<uint32_t>(keyLen);
    std::memcpy(buf.data(), &totalLen, sizeof(totalLen));
    std::memcpy(buf.data() + 8, &chunkSize, sizeof(chunkSize));
    std::memcpy(buf.data() + 12, &klen, sizeof(klen));
    std::memcpy(buf.data() + KVU_META_FIXED, key, keyLen);
    return buf;
}

BResult ReadMeta(kvu_ctx_t *ctx, const std::string &metaKey, ObjMeta &meta)
{
    uint64_t size = 0;
    uint64_t mtime = 0;
    int ret = kvu::kvu_stat(ctx, metaKey.c_str(), &size, &mtime);
    if (ret != BIO_OK) {
        return ret; /* 无元数据：按小对象直存处理 */
    }
    if (size < KVU_META_FIXED || size > KVU_META_FIXED + kvu::KVU_USER_KEY_MAX) {
        LOG_ERROR("Invalid kvu object meta size:" << size << ".");
        return BIO_UFS_IOERR;
    }
    std::vector<char> buf(static_cast<size_t>(size));
    ret = kvu::kvu_get(ctx, metaKey.c_str(), buf.data(), static_cast<uint32_t>(size), 0);
    if (ret != BIO_OK) {
        return ret;
    }
    uint32_t chunkSize = 0;
    uint32_t keyLen = 0;
    std::memcpy(&meta.totalLen, buf.data(), sizeof(meta.totalLen));
    std::memcpy(&chunkSize, buf.data() + 8, sizeof(chunkSize));
    std::memcpy(&keyLen, buf.data() + 12, sizeof(keyLen));
    if (chunkSize == 0 || chunkSize > KVU_CHUNK_UNIT || keyLen > size - KVU_META_FIXED) {
        LOG_ERROR("Invalid kvu object meta, chunkSize:" << chunkSize << ", keyLen:" << keyLen << ".");
        return BIO_UFS_IOERR;
    }
    meta.chunkSize = chunkSize;
    meta.mtime = mtime;
    meta.userKey.assign(buf.data() + KVU_META_FIXED, keyLen);
    return BIO_OK;
}

/* Read meta and verify ownership: internal key is a 64-bit hash; on the very
 * unlikely collision treat it as not-this-key to avoid reading another object. */
BResult ReadOwnMeta(kvu_ctx_t *ctx, const char *key, const std::string &metaKey, ObjMeta &meta)
{
    BResult ret = ReadMeta(ctx, metaKey, meta);
    if (ret != BIO_OK) {
        return ret;
    }
    if (meta.userKey != key) {
        return BIO_NOT_EXISTS;
    }
    return BIO_OK;
}

uint64_t ChunkCount(const ObjMeta &meta)
{
    return (meta.totalLen + meta.chunkSize - 1) / meta.chunkSize;
}

BResult DeleteMetaAndChunks(kvu_ctx_t *ctx, const char *key, const std::string &metaKey, const ObjMeta &meta)
{
    BResult result = BIO_OK;
    uint64_t count = ChunkCount(meta);
    for (uint64_t i = 0; i < count; ++i) {
        int ret = kvu::kvu_delete(ctx, MakeChunkKey(key, static_cast<uint32_t>(i)).c_str());
        if (ret != BIO_OK && ret != BIO_NOT_EXISTS) {
            result = ret;
        }
    }
    int ret = kvu::kvu_delete(ctx, metaKey.c_str());
    if (ret != BIO_OK && ret != BIO_NOT_EXISTS) {
        result = ret;
    }
    return result;
}

struct ListSink {
    int (*emit)(void *user, const char *key, uint64_t size, uint64_t mtime){nullptr};
    void *user{nullptr};
    uint32_t count{0};
    uint32_t cap{static_cast<uint32_t>(KVU_LIST_CAP)};
    kvu_ctx_t *ctx{nullptr};
    std::string prefix;
};

bool PrefixMatch(const std::string &key, const std::string &prefix)
{
    return prefix.empty() ||
        (key.size() >= prefix.size() && key.compare(0, prefix.size(), prefix) == 0);
}

int ListRecord(void *user, const char *devKey, uint64_t size, uint64_t mtime)
{
    auto *sink = static_cast<ListSink *>(user);
    if (devKey[0] == KVU_INTERNAL_TAG) {
        if (devKey[1] == KVU_META_TAG) {
            ObjMeta meta;
            if (ReadMeta(sink->ctx, std::string(devKey), meta) == BIO_OK &&
                PrefixMatch(meta.userKey, sink->prefix)) {
                int stop = sink->emit(sink->user, meta.userKey.c_str(), meta.totalLen, mtime);
                sink->count++;
                if (stop != 0) {
                    return 1;
                }
            }
        }
        /* 分片内部键不对外暴露 */
        return sink->count >= sink->cap ? 1 : 0;
    }
    if (PrefixMatch(devKey, sink->prefix)) {
        int stop = sink->emit(sink->user, devKey, size, mtime);
        sink->count++;
        if (stop != 0) {
            return 1;
        }
    }
    return sink->count >= sink->cap ? 1 : 0;
}

int EmitToMap(void *user, const char *key, uint64_t size, uint64_t mtime)
{
    auto *out = static_cast<std::unordered_map<std::string, FileSystem::ObjStat> *>(user);
    (*out)[std::string(key)] = FileSystem::ObjStat{size, static_cast<time_t>(mtime)};
    return 0;
}

int EmitToCallback(void *user, const char *key, uint64_t size, uint64_t mtime)
{
    auto *bridge = static_cast<KvListBridgeCtx *>(user);
    return bridge->cb(bridge->user, key, size, mtime);
}

BResult Iterate(kvu_ctx_t *ctx, const char *prefix, ListSink &sink)
{
    sink.ctx = ctx;
    sink.prefix = prefix != nullptr ? prefix : "";
    return kvu::kvu_list(ctx, "", ListRecord, &sink);
}
} // namespace

BResult KvuSystem::Init()
{
    if (mInited) {
        return BIO_OK;
    }

    auto conf = UnderFsConfig::Instance();
    if (conf == nullptr) {
        LOG_ERROR("KvuSystem init failed, underfs config is null.");
        return BIO_UFS_IOERR;
    }
    const BioConfig::KvuConfig &kvu = conf->GetUnderFsConfig().kvuConfig;

    kvu_params_t params;
    params.device = kvu.device.c_str();
    params.libPath = kvu.libPath.empty() ? nullptr : kvu.libPath.c_str();
    params.keyspace = kvu.keyspace.c_str();

    int ret = kvu::kvu_init(&params, &mCtx);
    if (ret != BIO_OK || mCtx == nullptr) {
        LOG_ERROR("KvuSystem init failed, ret:" << ret << ".");
        mCtx = nullptr;
        return BIO_UFS_IOERR;
    }
    mInited = true;
    return BIO_OK;
}

void KvuSystem::Stop()
{
    if (mCtx != nullptr) {
        kvu::kvu_stop(mCtx);
        mCtx = nullptr;
    }
    mInited = false;
}

BResult KvuSystem::Put(const char *key, const char *value, const size_t len)
{
    if (!mInited || key == nullptr || value == nullptr || len == 0) {
        return BIO_INVALID_PARAM;
    }
    size_t keyLen = std::strlen(key);
    if (keyLen == 0 || keyLen > kvu::KVU_USER_KEY_MAX) {
        return BIO_INVALID_PARAM;
    }

    const std::string metaKey = MakeMetaKey(key);
    ObjMeta oldMeta;
    bool hadMeta = ReadOwnMeta(mCtx, key, metaKey, oldMeta) == BIO_OK;
    uint64_t now = static_cast<uint64_t>(time(nullptr));

    if (len <= KVU_CHUNK_UNIT) {
        /* 小对象直存：若之前是分片对象，先清理旧分片与元数据 */
        if (hadMeta) {
            (void)DeleteMetaAndChunks(mCtx, key, metaKey, oldMeta);
        }
        return kvu::kvu_put(mCtx, key, value, static_cast<uint32_t>(len), now);
    }

    /* 大对象：清理旧的直存表示，写分片，最后写元数据完成提交 */
    uint64_t plainSize = 0;
    uint64_t plainMtime = 0;
    if (kvu::kvu_stat(mCtx, key, &plainSize, &plainMtime) == BIO_OK) {
        (void)kvu::kvu_delete(mCtx, key);
    }
    uint64_t count = (len + KVU_CHUNK_UNIT - 1) / KVU_CHUNK_UNIT;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t off = i * KVU_CHUNK_UNIT;
        uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(KVU_CHUNK_UNIT, len - off));
        std::string chunkKey = MakeChunkKey(key, static_cast<uint32_t>(i));
        int ret = kvu::kvu_put(mCtx, chunkKey.c_str(), value + off, n, now);
        if (ret != BIO_OK) {
            LOG_ERROR("Put kvu chunk failed, key:" << key << ", index:" << i << ", ret:" << ret << ".");
            return ret;
        }
    }
    if (hadMeta) {
        uint64_t oldCount = ChunkCount(oldMeta);
        for (uint64_t i = count; i < oldCount; ++i) {
            (void)kvu::kvu_delete(mCtx, MakeChunkKey(key, static_cast<uint32_t>(i)).c_str());
        }
    }
    std::vector<char> meta = BuildMeta(len, static_cast<uint32_t>(KVU_CHUNK_UNIT), key, keyLen);
    return kvu::kvu_put(mCtx, metaKey.c_str(), meta.data(), static_cast<uint32_t>(meta.size()), now);
}

BResult KvuSystem::Get(const char *key, char *value, const size_t len, const uint64_t off)
{
    if (!mInited || key == nullptr || value == nullptr) {
        return BIO_INVALID_PARAM;
    }
    size_t keyLen = std::strlen(key);
    if (keyLen == 0 || keyLen > kvu::KVU_USER_KEY_MAX) {
        return BIO_INVALID_PARAM;
    }

    ObjMeta meta;
    if (ReadOwnMeta(mCtx, key, MakeMetaKey(key), meta) == BIO_OK) {
        if (off >= meta.totalLen || len == 0) {
            return BIO_OK; /* 与设备 clamp 语义一致：越界读返回 0 有效字节 */
        }
        uint64_t toRead = std::min<uint64_t>(len, meta.totalLen - off);
        uint64_t done = 0;
        while (done < toRead) {
            uint64_t absOff = off + done;
            uint32_t index = static_cast<uint32_t>(absOff / meta.chunkSize);
            uint64_t inChunk = absOff % meta.chunkSize;
            uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(meta.chunkSize - inChunk, toRead - done));
            int ret = kvu::kvu_get(mCtx, MakeChunkKey(key, index).c_str(), value + done, n, inChunk);
            if (ret != BIO_OK) {
                return ret;
            }
            done += n;
        }
        return BIO_OK;
    }
    if (len > IO_MAX_LEN) {
        LOG_ERROR("Legacy kvu object read exceeds device cap, key:" << key << ", len:" << len << ".");
        return BIO_INVALID_PARAM;
    }
    return kvu::kvu_get(mCtx, key, value, static_cast<uint32_t>(len), off);
}

BResult KvuSystem::Delete(const char *key)
{
    if (!mInited || key == nullptr) {
        return BIO_INVALID_PARAM;
    }
    size_t keyLen = std::strlen(key);
    if (keyLen == 0 || keyLen > kvu::KVU_USER_KEY_MAX) {
        return BIO_INVALID_PARAM;
    }

    const std::string metaKey = MakeMetaKey(key);
    ObjMeta meta;
    if (ReadOwnMeta(mCtx, key, metaKey, meta) == BIO_OK) {
        BResult ret = DeleteMetaAndChunks(mCtx, key, metaKey, meta);
        (void)kvu::kvu_delete(mCtx, key); /* 清理直存残留 */
        return ret;
    }
    return kvu::kvu_delete(mCtx, key);
}

BResult KvuSystem::Stat(const char *key, ObjStat &objStat)
{
    if (!mInited || key == nullptr) {
        return BIO_INVALID_PARAM;
    }
    size_t keyLen = std::strlen(key);
    if (keyLen == 0 || keyLen > kvu::KVU_USER_KEY_MAX) {
        return BIO_INVALID_PARAM;
    }

    ObjMeta meta;
    if (ReadOwnMeta(mCtx, key, MakeMetaKey(key), meta) == BIO_OK) {
        objStat.size = meta.totalLen;
        objStat.time = static_cast<time_t>(meta.mtime);
        return BIO_OK;
    }
    uint64_t size = 0;
    uint64_t mtime = 0;
    int ret = kvu::kvu_stat(mCtx, key, &size, &mtime);
    if (ret != BIO_OK) {
        return ret;
    }
    if (size > IO_MAX_LEN) {
        return BIO_NOT_EXISTS;
    }
    objStat.size = size;
    objStat.time = static_cast<time_t>(mtime);
    return BIO_OK;
}

BResult KvuSystem::List(const char *prefix, std::unordered_map<std::string, ObjStat> &objStat)
{
    if (!mInited) {
        return BIO_INVALID_PARAM;
    }
    ListSink sink;
    sink.emit = EmitToMap;
    sink.user = &objStat;
    BResult ret = Iterate(mCtx, prefix, sink);
    if (ret != BIO_OK) {
        objStat.clear();
        return ret;
    }
    return BIO_OK;
}

/* ---- UfsKvDirect：KV 直连通道（KV 语义模式，设计文档第 3.1 节）----
 * 与 FileSystem 语义共用同一套分片编排：大 value（>4 MiB）对调用方透明。 */

BResult KvuSystem::KvPut(const char *key, const char *value, const size_t len)
{
    return Put(key, value, len);
}

BResult KvuSystem::KvGet(const char *key, char *value, const size_t len, const uint64_t off)
{
    return Get(key, value, len, off);
}

BResult KvuSystem::KvDelete(const char *key)
{
    return Delete(key);
}

BResult KvuSystem::KvStat(const char *key, uint64_t *size, uint64_t *mtime)
{
    if (!mInited || key == nullptr || size == nullptr || mtime == nullptr) {
        return BIO_INVALID_PARAM;
    }
    ObjStat stat;
    BResult ret = Stat(key, stat);
    if (ret != BIO_OK) {
        return ret;
    }
    *size = stat.size;
    *mtime = static_cast<uint64_t>(stat.time);
    return BIO_OK;
}

BResult KvuSystem::KvList(const char *prefix, UfsKvListCb cb, void *user)
{
    if (!mInited || cb == nullptr) {
        return BIO_INVALID_PARAM;
    }
    KvListBridgeCtx bridge;
    bridge.cb = cb;
    bridge.user = user;
    ListSink sink;
    sink.emit = EmitToCallback;
    sink.user = &bridge;
    sink.cap = UINT32_MAX; /* 直连通道流式无封顶 */
    return Iterate(mCtx, prefix, sink);
}
} // namespace bio
} // namespace ock