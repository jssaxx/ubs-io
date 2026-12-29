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

#ifndef BOOSTIO_LOCALSYSTEM_H
#define BOOSTIO_LOCALSYSTEM_H

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include "bio_lock.h"
#include "file_eviction_policy.h"
#include "file_system.h"
#include "local_file_pack.h"
#include "underfs_c.h"

namespace ock {
namespace bio {
class LocalSystem : public FileSystem {
public:
    BResult ResolvePath(const char *key, uint32_t slot, char *path, size_t capacity) noexcept;

    virtual ~LocalSystem() noexcept;

    BResult Init() noexcept override;

    void Stop() noexcept override;

    BResult Put(const char *key, const char *value, const size_t len) noexcept override;

    BResult PutV(const char *key, const iovec *iovs, size_t iovCount) noexcept;

    BResult Get(const char *key, char *value, const size_t len, const uint64_t off) noexcept override;

    BResult GetWithRealLen(const char *key, char *value, const size_t len, const uint64_t off,
                           size_t &realLen) noexcept override;

    BResult Delete(const char *key) noexcept override;

    BResult Exist(const char *key) noexcept override;

    BResult Stat(const char *key, ObjStat &objStat) noexcept override;

    BResult List(const char *prefix, std::unordered_map<std::string, ObjStat> &objStat) noexcept override;

    BResult ScanKeys(UfsLocalKeyInfo **items, uint64_t *count) noexcept;

    BResult GetStorageMetrics(UfsStorageMetrics &metrics) noexcept;

    void SetMetaEventCallback(UfsLocalMetaEventCallback callback, void *context) noexcept;

protected:
    BResult InitializeFileSystem() noexcept;

    void StopFileSystem() noexcept;

    BResult DeleteFile(const std::string &filePath) const noexcept;

    // valueSize bounds payload reads. The reference pins indexed files during access.
    virtual BResult LookupFile(const char *key, std::string &filePath, uint64_t &valueSize,
                               FileReference &reference) noexcept;

    BResult BuildHash(const char *key, std::string &hashHex) const noexcept;

    std::string BuildLeafPath(const std::string &hashHex) const noexcept;

    std::string BuildFilePath(const std::string &leafPath, const std::string &hashHex) const noexcept;

    BResult EnsureLeafDirectory(const std::string &hashHex, std::string &leafPath) const noexcept;

    BResult HandleOpenError(const char *operation, int32_t errorCode) const noexcept;

private:
    static int32_t WriteAndClose(int32_t fd, const iovec *iovs, size_t iovCount, size_t fileBytes) noexcept;

    void StopLocalSystem() noexcept;

    BResult InitializeEviction() noexcept;

    BResult InitializeCapacity(const BioConfig::LocalConfig &config) noexcept;

    BResult RecoverEvictionState() noexcept;

    BResult ReserveWriteSpace(const std::string &key, uint64_t bytes) noexcept;

    // Claims eviction ownership before locking; requiredBytes must already be reserved by this write.
    BResult CheckAndEvict(uint64_t requiredBytes = 0) noexcept;

    void ReleaseWriteSpace(const std::string &key, uint64_t bytes) noexcept;

    // Quarantine requires exclusive directory ownership and no reserved writes under mEvictionMutex.
    BResult CollectRecoveryFiles(FileIndex &index, uint64_t &used) const noexcept;

    BResult CollectLeafFiles(int firstFd, const std::string &firstName, FileIndex &index,
                             uint64_t &used) const noexcept;

    // Caller holds mEvictionMutex.
    BResult EvictFiles(uint64_t requiredBytes) noexcept;

    BResult DeleteEvictionCandidate(const EvictionCandidate &candidate, bool &deleted) noexcept;

    void EvictionLoop() noexcept;

    void NotifyMetaEvent(UfsLocalMetaEventType type, const std::string &key) noexcept;

    BResult ReadFileMetadata(int fd, std::string &key, FileRecord &record, bool &corrupt) const noexcept;

    using Sha256Function = unsigned char *(*)(const unsigned char *data, size_t len, unsigned char *digest);

    static std::string BuildLeafPath(const std::string &root, const std::string &hashHex);

    BResult OpenFile(const std::string &hashHex, const std::string &finalPath, int32_t &fd) const noexcept;

    BResult EnsureDirectory(const std::string &path) const noexcept;

    BResult ReadWithTail(int32_t fd, char *value, size_t len, uint64_t off, size_t &realLen) const noexcept;

protected:
    static bool IsDirectIoAligned(const char *value, size_t len, uint64_t off) noexcept;

    // realLen counts bytes already in value. Pass zero for a new read or the completed prefix to resume.
    BResult ReadAvailable(int32_t fd, char *value, size_t len, uint64_t off, size_t &realLen,
                          bool useDirectIo) const noexcept;

    virtual BResult ReadValue(const char *key, char *value, size_t len, uint64_t off, size_t &realLen,
                              bool requireFullLength) noexcept;

    // Calls share the lock; initialization and shutdown wait for all calls to finish.
    ReadWriteLock mLifecycleLock;

private:
    std::string mStorageRoot;
    std::string mRootPath;
    void *mCryptoHandle{nullptr};
    Sha256Function mSha256{nullptr};
    int mRootFd{-1};
    // Per-slot quota fixed at initialization.
    uint64_t mCapacityBytes{0};
    uint32_t mHighWaterLevel{DEFAULT_LOCAL_HIGH_WATER_LEVEL};
    // Protected by mEvictionMutex; detached files remain used until physical deletion completes.
    uint64_t mUsedBytes{0};
    uint64_t mReservedBytes{0};
    uint32_t mCheckIntervalSeconds{DEFAULT_LOCAL_CHECK_INTERVAL};
    std::unique_ptr<FileEvictionPolicy> mEvictionPolicy;
    std::atomic<bool> mEvictionStopping{true};
    // One capacity check and eviction pass per instance; concurrent triggers return BIO_INNER_RETRY.
    std::atomic<bool> mEvictionInProgress{false};
    std::mutex mEvictionWaitMutex;
    // Protects capacity accounting and key reuse through deletion; data reads/writes never hold it.
    std::mutex mEvictionMutex;
    std::mutex mCallbackMutex;
    std::condition_variable mEvictionCond;
    std::thread mEvictionThread;
    UfsLocalMetaEventCallback mMetaEventCallback{nullptr};
    void *mMetaEventContext{nullptr};
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_LOCALSYSTEM_H
