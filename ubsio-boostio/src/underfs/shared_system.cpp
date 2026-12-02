/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
 *
 * ubs-io is licensed under the Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *      http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include "securec.h"
#include <sys/stat.h>
#include "bio_def.h"
#include "bio_log.h"
#include "shared_system.h"

namespace ock {
namespace bio {

namespace {
constexpr char MAGIC[] = "UBSF2";
constexpr size_t KEY_LEN_OFFSET = sizeof(MAGIC) - 1;
constexpr size_t VALUE_LEN_OFFSET = KEY_LEN_OFFSET + sizeof(uint16_t);
constexpr size_t SESSION_LEN_OFFSET = VALUE_LEN_OFFSET + sizeof(uint64_t);
constexpr size_t FOOTER_SIZE = SESSION_LEN_OFFSET + 1;
constexpr size_t FIXED_TAIL_SIZE = UBSIO_KV_MAX_SESSION_BYTES + FOOTER_SIZE;
using FileTail = std::array<char, LOCAL_FILE_MAX_KEY_SIZE + FIXED_TAIL_SIZE>;
static_assert(UBSIO_KV_MAX_SESSION_BYTES <= UINT8_MAX, "Session length must fit in the shared footer.");

// Shared v2 files end with [key][zero-padded session][magic, key length, value length, session length].
// The fixed session slot also lets ordinary Stat and Get bound the value without reading the tail.
BResult GetValueSize(const struct stat &status, size_t tailSize, uint64_t &valueSize)
{
    if (!S_ISREG(status.st_mode) || status.st_size < 0 || static_cast<uint64_t>(status.st_size) < tailSize) {
        return BIO_UFS_IOERR;
    }
    valueSize = static_cast<uint64_t>(status.st_size) - tailSize;
    return valueSize <= IO_MAX_LEN ? BIO_OK : BIO_UFS_IOERR;
}

BResult EncodeTail(const UbsioKvObjectPut &request, size_t keyLen, FileTail &tail)
{
    if (request.sessionLen > UBSIO_KV_MAX_SESSION_BYTES || (request.sessionLen != 0 &&
        (request.sessionId == nullptr || memchr(request.sessionId, '\0', request.sessionLen) != nullptr))) {
        return BIO_INVALID_PARAM;
    }
    if (memcpy_s(tail.data(), tail.size(), request.key, keyLen) != EOK ||
        (request.sessionLen != 0 && memcpy_s(tail.data() + keyLen, UBSIO_KV_MAX_SESSION_BYTES,
            request.sessionId, request.sessionLen) != EOK)) {
        return BIO_INNER_ERR;
    }
    char *footer = tail.data() + keyLen + UBSIO_KV_MAX_SESSION_BYTES;
    std::copy_n(MAGIC, KEY_LEN_OFFSET, footer);
    LocalFilePack::EncodeInteger(footer + KEY_LEN_OFFSET, keyLen, sizeof(uint16_t));
    LocalFilePack::EncodeInteger(footer + VALUE_LEN_OFFSET, request.size, sizeof(uint64_t));
    footer[SESSION_LEN_OFFSET] = static_cast<char>(request.sessionLen);
    return BIO_OK;
}

BResult DecodeTail(const FileTail &tail, const char *key, size_t keyLen, uint64_t valueSize, UbsioKvObjectStat &info)
{
    const char *session = tail.data() + keyLen;
    const char *footer = session + UBSIO_KV_MAX_SESSION_BYTES;
    const auto sessionLen = static_cast<uint8_t>(footer[SESSION_LEN_OFFSET]);
    if (memcmp(footer, MAGIC, KEY_LEN_OFFSET) != 0 ||
        LocalFilePack::DecodeInteger(footer + KEY_LEN_OFFSET, sizeof(uint16_t)) != keyLen ||
        LocalFilePack::DecodeInteger(footer + VALUE_LEN_OFFSET, sizeof(uint64_t)) != valueSize ||
        memcmp(tail.data(), key, keyLen) != 0 || sessionLen > UBSIO_KV_MAX_SESSION_BYTES ||
        memchr(session, '\0', sessionLen) != nullptr) {
        return BIO_UFS_IOERR;
    }
    if (sessionLen != 0 && memcpy_s(info.sessionId, sizeof(info.sessionId), session, sessionLen) != EOK) {
        return BIO_INNER_ERR;
    }
    info.sessionLen = sessionLen;
    return BIO_OK;
}
}

BResult SharedSystem::Init() noexcept
{
    WriteLocker<ReadWriteLock> lifecycle(&mLifecycleLock);
    if (mInited) {
        return BIO_OK;
    }
    BResult ret = InitializeFileSystem();
    if (UNLIKELY(ret != BIO_OK)) {
        return ret;
    }
    mInited = true;
    LOG_INFO("Shared UnderFS initialize success.");
    return BIO_OK;
}

void SharedSystem::Stop() noexcept
{
    WriteLocker<ReadWriteLock> lifecycle(&mLifecycleLock);
    StopFileSystem();
}

BResult SharedSystem::Put(const char *key, const char *value, const size_t len) noexcept
{
    return PutWithSession({key, value, len, nullptr, 0, BIO_OK});
}

BResult SharedSystem::PutWithSession(const UbsioKvObjectPut &request) noexcept
{
    ReadLocker<ReadWriteLock> lifecycle(&mLifecycleLock);
    if (UNLIKELY(!mInited)) {
        return BIO_NOT_READY;
    }
    if (UNLIKELY((request.value == nullptr && request.size != 0) || request.size > IO_MAX_LEN)) {
        return BIO_INVALID_PARAM;
    }
    std::string hashHex;
    BResult ret = BuildHash(request.key, hashHex);
    if (UNLIKELY(ret != BIO_OK)) {
        return ret;
    }
    FileTail tail{};
    const size_t keyLen = strlen(request.key);
    ret = EncodeTail(request, keyLen, tail);
    if (ret != BIO_OK) {
        return ret;
    }
    std::string temporaryPath;
    std::string finalPath;
    bool outOfSpace = false;
    ret = WriteTemporaryValue(hashHex, static_cast<const char *>(request.value), request.size, 0,
        temporaryPath, finalPath, outOfSpace, tail.data(), keyLen + FIXED_TAIL_SIZE);
    if (UNLIKELY(ret != BIO_OK)) {
        if (!temporaryPath.empty()) {
            CleanupTemporaryFile(temporaryPath);
        }
        return ret;
    }
    ret = PublishFile(temporaryPath, finalPath, outOfSpace);
    if (UNLIKELY(ret != BIO_OK)) {
        CleanupTemporaryFile(temporaryPath);
    }
    return ret;
}

BResult SharedSystem::OpenValue(const char *key, int &fd, bool &legacy, uint64_t &valueSize) const noexcept
{
    std::string path;
    BResult ret = BuildFilePath(key, path);
    if (ret != BIO_OK) {
        return ret;
    }
    constexpr int flags = O_RDONLY | O_CLOEXEC;
    fd = open(path.c_str(), flags);
    legacy = fd < 0 && errno == ENOENT;
    if (legacy) {
        fd = open(LegacySharedPath(path).c_str(), flags);
    }
    if (fd < 0) {
        return HandleOpenError("Open shared UnderFS file", errno);
    }
    struct stat status{};
    ret = fstat(fd, &status) == 0 ? GetValueSize(status, legacy ? 0 : strlen(key) + FIXED_TAIL_SIZE, valueSize) :
        BIO_UFS_IOERR;
    if (ret != BIO_OK) {
        close(fd);
    }
    return ret;
}

BResult SharedSystem::ReadValue(const char *key, char *value, size_t len, uint64_t off, size_t &realLen,
    bool requireFullLength) noexcept
{
    realLen = 0;
    if ((len != 0 && value == nullptr) || off > IO_MAX_LEN || len > IO_MAX_LEN - off) {
        return BIO_INVALID_PARAM;
    }
    int fd = -1;
    bool legacy = false;
    uint64_t valueSize = 0;
    BResult ret = OpenValue(key, fd, legacy, valueSize);
    if (ret != BIO_OK) {
        return ret;
    }
    const size_t available = off < valueSize ? std::min<uint64_t>(len, valueSize - off) : 0;
    if (len != 0 && (available == 0 || (requireFullLength && available < len))) {
        ret = BIO_READ_EXCEED;
    } else {
        const bool aligned = available != 0 && IsDirectIoAligned(value, available, off);
        const bool direct = aligned && fcntl(fd, F_SETFL, O_DIRECT) == 0;
        ret = ReadAvailable(fd, value, available, off, realLen, direct);
        if (ret == BIO_OK && requireFullLength && realLen != len) {
            ret = BIO_READ_EXCEED;
        }
    }
    return close(fd) != 0 && ret == BIO_OK ? BIO_UFS_IOERR : ret;
}

BResult SharedSystem::Exist(const char *key) noexcept
{
    ObjStat stat{};
    return Stat(key, stat);
}

BResult SharedSystem::Delete(const char *key) noexcept
{
    ReadLocker<ReadWriteLock> lifecycle(&mLifecycleLock);
    if (UNLIKELY(!mInited)) {
        return BIO_NOT_READY;
    }
    std::string filePath;
    BResult ret = BuildFilePath(key, filePath);
    if (UNLIKELY(ret != BIO_OK)) {
        return ret;
    }
    // Remove v1 first so deleting an overwritten key cannot expose its older value.
    const BResult old = DeleteFile(LegacySharedPath(filePath));
    if (old != BIO_OK && old != BIO_NOT_EXISTS) {
        return old;
    }
    ret = DeleteFile(filePath);
    return ret == BIO_NOT_EXISTS ? old : ret;
}

BResult SharedSystem::Stat(const char *key, ObjStat &objStat) noexcept
{
    ReadLocker<ReadWriteLock> lifecycle(&mLifecycleLock);
    if (UNLIKELY(!mInited)) {
        return BIO_NOT_READY;
    }
    std::string filePath;
    BResult ret = BuildFilePath(key, filePath);
    if (UNLIKELY(ret != BIO_OK)) {
        return ret;
    }
    struct stat fileStat{};
    bool legacy = false;
    if (stat(filePath.c_str(), &fileStat) != 0) {
        if (errno != ENOENT) {
            return HandleOpenError("Stat shared UnderFS file", errno);
        }
        legacy = true;
        if (stat(LegacySharedPath(filePath).c_str(), &fileStat) != 0) {
            return HandleOpenError("Stat shared UnderFS v1 file", errno);
        }
    }
    objStat.time = fileStat.st_ctime;
    return GetValueSize(fileStat, legacy ? 0 : strlen(key) + FIXED_TAIL_SIZE, objStat.size);
}

BResult SharedSystem::StatWithSession(const char *key, UbsioKvObjectStat &info) noexcept
{
    ReadLocker<ReadWriteLock> lifecycle(&mLifecycleLock);
    info = {};
    int fd = -1;
    bool legacy = false;
    uint64_t size = 0;
    BResult ret = mInited ? OpenValue(key, fd, legacy, size) : BIO_NOT_READY;
    if (ret == BIO_OK) {
        if (!legacy) {
            FileTail tail;
            const size_t keyLen = strlen(key);
            const size_t tailSize = keyLen + FIXED_TAIL_SIZE;
            size_t got = 0;
            ret = ReadAvailable(fd, tail.data(), tailSize, size, got, false);
            ret = ret == BIO_OK && got == tailSize ? DecodeTail(tail, key, keyLen, size, info) : BIO_UFS_IOERR;
        }
        if (close(fd) != 0 && ret == BIO_OK) {
            ret = BIO_UFS_IOERR;
        }
    }
    if (ret == BIO_OK) {
        info.size = size;
    } else {
        info.sessionLen = 0;
    }
    info.result = ret;
    return ret;
}
}
}
