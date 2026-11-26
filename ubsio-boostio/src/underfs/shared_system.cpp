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

#include "shared_system.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "bio_def.h"
#include "bio_log.h"
#include "bio_trace.h"
#include "securec.h"

namespace ock {
namespace bio {

namespace {
constexpr char TEMPORARY_FILE_PREFIX[] = ".tmp.";
constexpr char TEMPORARY_FILE_TEMPLATE[] = ".XXXXXX";
constexpr char MAGIC[] = "UBSF1";
constexpr size_t MAGIC_SIZE = sizeof(MAGIC) - 1;
constexpr size_t VALUE_LEN_OFFSET = MAGIC_SIZE;
constexpr size_t SESSION_LEN_OFFSET = VALUE_LEN_OFFSET + sizeof(uint64_t);
constexpr size_t FOOTER_SIZE = SESSION_LEN_OFFSET + sizeof(uint8_t);
constexpr size_t FIXED_TAIL_SIZE = UBSIO_KV_MAX_SESSION_BYTES + FOOTER_SIZE;
using FileTail = std::array<char, FIXED_TAIL_SIZE>;
static_assert(UBSIO_KV_MAX_SESSION_BYTES <= UINT8_MAX, "Session length must fit in the shared footer.");

// Shared v1 files end with [zero-padded session][magic, LE64 value length, session length].
// The fixed session slot also lets ordinary Stat and Get bound the value without reading the tail.
BResult GetValueSize(const struct stat &status, uint64_t &valueSize)
{
    if (UNLIKELY(!S_ISREG(status.st_mode) || status.st_size < static_cast<off_t>(FIXED_TAIL_SIZE))) {
        LOG_ERROR("Invalid shared file, mode:" << status.st_mode << ", size:" << status.st_size << ".");
        return BIO_UFS_IOERR;
    }
    valueSize = static_cast<uint64_t>(status.st_size) - FIXED_TAIL_SIZE;
    return valueSize <= IO_MAX_LEN ? BIO_OK : BIO_UFS_IOERR;
}

BResult EncodeTail(const UbsioKvObjectPut &request, FileTail &tail)
{
    if (request.sessionLen > UBSIO_KV_MAX_SESSION_BYTES ||
        (request.sessionLen != 0 &&
         (request.sessionId == nullptr || memchr(request.sessionId, '\0', request.sessionLen) != nullptr))) {
        return BIO_INVALID_PARAM;
    }
    if (request.sessionLen != 0 &&
        memcpy_s(tail.data(), UBSIO_KV_MAX_SESSION_BYTES, request.sessionId, request.sessionLen) != EOK) {
        return BIO_INNER_ERR;
    }
    char *footer = tail.data() + UBSIO_KV_MAX_SESSION_BYTES;
    std::copy_n(MAGIC, MAGIC_SIZE, footer);
    LocalFilePack::EncodeInteger(footer + VALUE_LEN_OFFSET, request.size, sizeof(uint64_t));
    footer[SESSION_LEN_OFFSET] = static_cast<char>(request.sessionLen);
    return BIO_OK;
}

BResult DecodeTail(const FileTail &tail, uint64_t valueSize, UbsioKvObjectStat &info)
{
    const char *session = tail.data();
    const char *footer = session + UBSIO_KV_MAX_SESSION_BYTES;
    const auto sessionLen = static_cast<uint8_t>(footer[SESSION_LEN_OFFSET]);
    if (UNLIKELY(memcmp(footer, MAGIC, MAGIC_SIZE) != 0 ||
                 LocalFilePack::DecodeInteger(footer + VALUE_LEN_OFFSET, sizeof(uint64_t)) != valueSize ||
                 sessionLen > UBSIO_KV_MAX_SESSION_BYTES || memchr(session, '\0', sessionLen) != nullptr)) {
        LOG_ERROR("Invalid shared v1 file tail, valueSize:" << valueSize << ", sessionLen:"
                                                            << static_cast<uint32_t>(sessionLen) << ".");
        return BIO_UFS_IOERR;
    }
    if (sessionLen != 0 && memcpy_s(info.sessionId, sizeof(info.sessionId), session, sessionLen) != EOK) {
        return BIO_INNER_ERR;
    }
    info.sessionLen = sessionLen;
    return BIO_OK;
}

std::string BuildTemporaryPath(const std::string &leafPath, const std::string &hashHex) noexcept
{
    return leafPath + "/" + TEMPORARY_FILE_PREFIX + hashHex + TEMPORARY_FILE_TEMPLATE;
}

int32_t OpenTemporaryFile(std::string &temporaryPath, int32_t &fd) noexcept
{
    BIO_TRACE_START(UFS_TRACE_PUT_CREAT);
    fd = mkostemp(&temporaryPath[0], O_CLOEXEC);
    const int32_t errorCode = fd < 0 ? errno : 0;
    BIO_TRACE_END(UFS_TRACE_PUT_CREAT, fd < 0 ? BIO_UFS_IOERR : BIO_OK);
    return errorCode;
}

int32_t WriteAll(int32_t fd, const char *value, size_t len, off_t offset) noexcept
{
    size_t written = 0;
    while (written < len) {
        const ssize_t n = pwrite(fd, value + written, len - written, offset + static_cast<off_t>(written));
        if (UNLIKELY(n < 0 && errno == EINTR)) {
            continue;
        }
        if (UNLIKELY(n <= 0)) {
            return n < 0 ? errno : EIO;
        }
        written += static_cast<size_t>(n);
    }
    return 0;
}

// Shared writes submit the value and its tail together without copying the value.
int32_t WriteWithTail(int32_t fd, const char *value, size_t len, const char *tail, size_t tailSize) noexcept
{
    iovec parts[] = {{const_cast<char *>(value), len}, {const_cast<char *>(tail), tailSize}};
    ssize_t n;
    do {
        n = pwritev(fd, parts, 2, 0);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) {
        return n < 0 ? errno : EIO;
    }
    const auto written = static_cast<size_t>(n);
    if (written == len + tailSize) {
        return 0;
    }
    if (written < len) {
        const int32_t ret = WriteAll(fd, value + written, len - written, written);
        if (ret != 0) {
            return ret;
        }
    }
    const size_t tailWritten = written > len ? written - len : 0;
    return WriteAll(fd, tail + tailWritten, tailSize - tailWritten, len + tailWritten);
}
} // namespace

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
    ret = EncodeTail(request, tail);
    if (ret != BIO_OK) {
        return ret;
    }
    std::string temporaryPath;
    std::string finalPath;
    ret = WriteTemporaryFile(hashHex, static_cast<const char *>(request.value), request.size, tail.data(), tail.size(),
                             temporaryPath, finalPath);
    if (UNLIKELY(ret != BIO_OK)) {
        if (!temporaryPath.empty()) {
            CleanupTemporaryFile(temporaryPath);
        }
        return ret;
    }
    ret = PublishFile(temporaryPath, finalPath);
    if (UNLIKELY(ret != BIO_OK)) {
        CleanupTemporaryFile(temporaryPath);
    }
    return ret;
}

BResult SharedSystem::WriteTemporaryFile(const std::string &hashHex, const char *value, size_t fileSize,
                                         const char *tail, size_t tailSize, std::string &temporaryPath,
                                         std::string &finalPath) const noexcept
{
    std::string leafPath;
    int32_t fd = -1;
    BResult ret = CreateTemporaryFile(hashHex, leafPath, temporaryPath, fd);
    if (UNLIKELY(ret != BIO_OK)) {
        temporaryPath.clear();
        return ret;
    }
    finalPath = BuildFilePath(leafPath, hashHex);
    return WriteAndClose(fd, value, fileSize, tail, tailSize) == 0 ? BIO_OK : BIO_UFS_IOERR;
}

int32_t SharedSystem::WriteAndClose(int32_t fd, const char *value, size_t len, const char *tail,
                                    size_t tailSize) noexcept
{
    BIO_TRACE_START(UFS_TRACE_PUT_WRITE);
    const int32_t writeError = WriteWithTail(fd, value, len, tail, tailSize);
    BIO_TRACE_END(UFS_TRACE_PUT_WRITE, writeError == 0 ? BIO_OK : BIO_UFS_IOERR);
    const int32_t closeRet = close(fd);
    const int32_t closeError = closeRet != 0 ? errno : 0;
    if (UNLIKELY(writeError != 0)) {
        LOG_ERROR("Write underfs value file failed, errno:" << writeError << ".");
        return writeError;
    }
    if (UNLIKELY(closeRet != 0)) {
        LOG_ERROR("Close underfs value file failed, errno:" << closeError << ".");
    }
    return closeError;
}

BResult SharedSystem::CreateTemporaryFile(const std::string &hashHex, std::string &leafPath, std::string &temporaryPath,
                                          int32_t &fd) const noexcept
{
    leafPath = BuildLeafPath(hashHex);
    temporaryPath = BuildTemporaryPath(leafPath, hashHex);
    int32_t errorCode = OpenTemporaryFile(temporaryPath, fd);
    if (errorCode == ENOENT) {
        BResult ret = EnsureLeafDirectory(hashHex, leafPath);
        if (UNLIKELY(ret != BIO_OK)) {
            return ret;
        }
        temporaryPath = BuildTemporaryPath(leafPath, hashHex);
        errorCode = OpenTemporaryFile(temporaryPath, fd);
    }
    if (UNLIKELY(errorCode != 0)) {
        LOG_ERROR("Create local underfs temporary file failed, errno:" << errorCode << ".");
        return BIO_UFS_IOERR;
    }
    return BIO_OK;
}

BResult SharedSystem::PublishFile(const std::string &temporaryPath, const std::string &finalPath) noexcept
{
    BIO_TRACE_START(UFS_TRACE_PUT_RENAME);
    const int32_t ret = rename(temporaryPath.c_str(), finalPath.c_str());
    const int32_t errorCode = ret != 0 ? errno : 0;
    BIO_TRACE_END(UFS_TRACE_PUT_RENAME, ret != 0 ? BIO_UFS_IOERR : BIO_OK);
    if (UNLIKELY(ret != 0)) {
        LOG_ERROR("Replace local underfs value file failed, errno:" << errorCode << ".");
        return BIO_UFS_IOERR;
    }
    return BIO_OK;
}

void SharedSystem::CleanupTemporaryFile(const std::string &temporaryPath) noexcept
{
    BIO_TRACE_START(UFS_TRACE_UNLINK);
    const int32_t ret = unlink(temporaryPath.c_str());
    const int32_t errorCode = ret != 0 ? errno : 0;
    BIO_TRACE_END(UFS_TRACE_UNLINK, ret != 0 ? BIO_UFS_IOERR : BIO_OK);
    if (UNLIKELY(ret != 0 && errorCode != ENOENT)) {
        LOG_WARN("Clean shared underfs temporary file failed, errno:" << errorCode << ".");
    }
}

BResult SharedSystem::BuildFilePathForKey(const char *key, std::string &filePath) const noexcept
{
    std::string hashHex;
    BResult ret = BuildHash(key, hashHex);
    if (UNLIKELY(ret != BIO_OK)) {
        return ret;
    }
    filePath = BuildFilePath(BuildLeafPath(hashHex), hashHex);
    return BIO_OK;
}

BResult SharedSystem::OpenValue(const char *key, int &fd, uint64_t &valueSize) const noexcept
{
    std::string path;
    BResult ret = BuildFilePathForKey(key, path);
    if (ret != BIO_OK) {
        return ret;
    }
    fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return HandleOpenError("Open shared UnderFS file", errno);
    }
    struct stat status {
    };
    ret = fstat(fd, &status) == 0 ? GetValueSize(status, valueSize) : BIO_UFS_IOERR;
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
    uint64_t valueSize = 0;
    BResult ret = OpenValue(key, fd, valueSize);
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
    BResult ret = BuildFilePathForKey(key, filePath);
    if (UNLIKELY(ret != BIO_OK)) {
        return ret;
    }
    return DeleteFile(filePath);
}

BResult SharedSystem::Stat(const char *key, ObjStat &objStat) noexcept
{
    ReadLocker<ReadWriteLock> lifecycle(&mLifecycleLock);
    if (UNLIKELY(!mInited)) {
        return BIO_NOT_READY;
    }
    std::string filePath;
    BResult ret = BuildFilePathForKey(key, filePath);
    if (UNLIKELY(ret != BIO_OK)) {
        return ret;
    }
    struct stat fileStat {
    };
    if (stat(filePath.c_str(), &fileStat) != 0) {
        return HandleOpenError("Stat shared UnderFS file", errno);
    }
    objStat.time = fileStat.st_ctime;
    return GetValueSize(fileStat, objStat.size);
}

BResult SharedSystem::StatWithSession(const char *key, UbsioKvObjectStat &info) noexcept
{
    ReadLocker<ReadWriteLock> lifecycle(&mLifecycleLock);
    info = {};
    int fd = -1;
    uint64_t size = 0;
    BResult ret = mInited ? OpenValue(key, fd, size) : BIO_NOT_READY;
    if (ret == BIO_OK) {
        FileTail tail;
        size_t got = 0;
        ret = ReadAvailable(fd, tail.data(), tail.size(), size, got, false);
        ret = ret == BIO_OK && got == tail.size() ? DecodeTail(tail, size, info) : BIO_UFS_IOERR;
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
} // namespace bio
} // namespace ock
