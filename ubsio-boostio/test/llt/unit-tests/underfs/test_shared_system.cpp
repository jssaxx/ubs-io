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

#include <sys/uio.h>
#include <algorithm>
#include <array>

#include "local_system_test_fixture.h"

using namespace ock::bio;
using namespace local_system_test;

namespace {
constexpr size_t SHARED_V1_FOOTER_SIZE = 14;
constexpr size_t SHARED_FIXED_TAIL = UBSIO_KV_MAX_SESSION_BYTES + SHARED_V1_FOOTER_SIZE;

ssize_t FailedWrite(int, const iovec *, int, off_t)
{
    ++writeAttempts;
    errno = ENOSPC;
    return -1;
}

// Simulate a short vector write ending first within the value, then within the tail.
ssize_t ShortWrite(int fd, const iovec *parts, int, off_t offset)
{
    const size_t valueSize = parts[0].iov_len;
    if (writeAttempts++ == 0) {
        return pwrite(fd, parts[0].iov_base, valueSize - 1, offset);
    }
    const ssize_t n = pwrite(fd, parts[0].iov_base, valueSize, offset);
    return n == static_cast<ssize_t>(valueSize) && pwrite(fd, parts[1].iov_base, 1, offset + n) == 1 ? n + 1 : -1;
}

TEST_F(TestSharedSystem, short_vector_writes_complete_the_value_and_session)
{
    Start();
    writeAttempts = 0;
    MOCKER(pwritev).expects(exactly(2)).will(invoke(ShortWrite));
    for (const char *key : {"short-value", "short-tail"}) {
        ASSERT_EQ(system.PutWithSession({key, "abc", 3, "xyz", 3, 0}), BIO_OK);
        char value[3]{};
        ASSERT_EQ(system.Get(key, value, sizeof(value), 0), BIO_OK);
        EXPECT_EQ(std::string(value, sizeof(value)), "abc");
        UbsioKvObjectStat info{};
        ASSERT_EQ(system.StatWithSession(key, info), BIO_OK);
        EXPECT_EQ(std::string(info.sessionId, info.sessionLen), "xyz");
    }
}

TEST_F(TestSharedSystem, factory_dispatches_shared_operations_through_base_interfaces)
{
    MockFileSystemCapacity(1);
    UnderFsConfig::Initialize(config);
    auto local = FileSystemFactory::CreateFileSystem(BIO_UNDERFS_LOCAL);
    EXPECT_NE(std::dynamic_pointer_cast<LocalSystem>(local), nullptr);
    EXPECT_EQ(std::dynamic_pointer_cast<SharedSystem>(local), nullptr);
    auto fileSystem = FileSystemFactory::CreateFileSystem(BIO_UNDERFS_SHARED);
    ASSERT_NE(std::dynamic_pointer_cast<SharedSystem>(fileSystem), nullptr);
    ASSERT_EQ(fileSystem->Init(), BIO_OK);
    ASSERT_EQ(fileSystem->Init(), BIO_OK);
    ASSERT_EQ(fileSystem->Put("scalar", "value", 5), BIO_OK);
    auto posix = std::dynamic_pointer_cast<LocalSystem>(fileSystem);
    ASSERT_NE(posix, nullptr);
    ASSERT_EQ(fileSystem->Put("shared", "shared", 6), BIO_OK);
    FileSystem::ObjStat status{};
    ASSERT_EQ(fileSystem->Stat("shared", status), BIO_OK);
    EXPECT_EQ(status.size, 6U);
    Start();
    ASSERT_EQ(system.Put("shared", "updated", 7), BIO_OK);
    char value[7]{};
    ASSERT_EQ(fileSystem->Get("shared", value, sizeof(value), 0), BIO_OK);
    EXPECT_EQ(std::string(value, sizeof(value)), "updated");
    ASSERT_EQ(fileSystem->Stat("shared", status), BIO_OK);
    EXPECT_EQ(status.size, 7U);
    ASSERT_EQ(fileSystem->Delete("scalar"), BIO_OK);
    EXPECT_EQ(fileSystem->Exist("scalar"), BIO_NOT_EXISTS);
    fileSystem->Stop();
    ASSERT_EQ(fileSystem->Init(), BIO_OK);
    size_t realLen = 0;
    ASSERT_EQ(fileSystem->GetWithRealLen("shared", value, sizeof(value), 2, realLen), BIO_OK);
    EXPECT_EQ(std::string(value, realLen), "dated");

    EXPECT_EQ(posix->mEvictionPolicy, nullptr);
    EXPECT_FALSE(posix->mEvictionThread.joinable());
    fileSystem->Stop();
}

TEST_F(TestSharedSystem, shared_preserves_directory_and_ignores_capacity)
{
    MockFileSystemCapacity(1);
    config.localConfig.slotIndex = 1;
    config.localConfig.deviceCount = 2;
    Start();
    EXPECT_EQ(system.mRootPath, root);
    EXPECT_NE(access((root + "/slot_1").c_str(), F_OK), 0);
    ASSERT_FALSE(system.mEvictionThread.joinable());
    EXPECT_EQ(system.mRootFd, -1);
    EXPECT_TRUE(Usage().files == 0);
    EXPECT_EQ(system.mEvictionPolicy, nullptr);
    EXPECT_EQ(system.mCapacityBytes, 0U);
    Write("shared-key", 'a', 1);
    std::string path;
    ASSERT_EQ(system.BuildFilePathForKey("shared-key", path), BIO_OK);
    struct stat fileStat {
    };
    ASSERT_EQ(stat(path.c_str(), &fileStat), 0);
    EXPECT_EQ(fileStat.st_size, 4097 + SHARED_FIXED_TAIL);
    std::ifstream file(path, std::ios::binary);
    std::vector<char> stored(4097);
    ASSERT_TRUE(file.read(stored.data(), stored.size()));
    EXPECT_EQ(stored, std::vector<char>(4097, 'a'));
    SharedSystem peer;
    ASSERT_EQ(peer.Init(), BIO_OK);
    std::vector<char> data(4097);
    ASSERT_EQ(peer.Get("shared-key", data.data(), data.size(), 0), BIO_OK);
    EXPECT_EQ(data, std::vector<char>(4097, 'a'));
    EXPECT_EQ(system.CheckAndEvict(), BIO_OK);
    EXPECT_EQ(system.Exist("shared-key"), BIO_OK);
    EXPECT_EQ(Usage().usedBytes, 0U);
    EXPECT_EQ(Usage().reservedBytes, 0U);
    EXPECT_TRUE(events.empty());
    peer.Stop();
}

TEST_F(TestSharedSystem, shared_reads_existing_v1_value_and_session)
{
    Start();
    std::string hash;
    ASSERT_EQ(system.BuildHash("existing-key", hash), BIO_OK);
    std::string leaf;
    ASSERT_EQ(system.EnsureLeafDirectory(hash, leaf), BIO_OK);
    const std::string path = system.BuildFilePath(leaf, hash);
    const std::string value = "existing-value";
    const std::string session = "session";
    {
        std::ofstream file(path, std::ios::binary);
        std::string slot = session;
        slot.resize(UBSIO_KV_MAX_SESSION_BYTES, '\0');
        // The fixture's value fits in the low byte of its little-endian uint64 length.
        std::array<char, sizeof(uint64_t)> valueLen{};
        valueLen.front() = static_cast<char>(value.size());
        file << value << slot << "UBSF1";
        file.write(valueLen.data(), static_cast<std::streamsize>(valueLen.size()));
        ASSERT_TRUE(file.put(static_cast<char>(session.size())));
    }
    char partial[32]{};
    size_t realLen = 0;
    ASSERT_EQ(system.GetWithRealLen("existing-key", partial, sizeof(partial), 5, realLen), BIO_OK);
    EXPECT_EQ(realLen, value.size() - 5);
    EXPECT_EQ(std::string(partial, realLen), value.substr(5));
    FileSystem::ObjStat status{};
    ASSERT_EQ(system.Stat("existing-key", status), BIO_OK);
    EXPECT_EQ(status.size, value.size());
    system.Stop();
    Start();
    std::vector<char> data(value.size());
    ASSERT_EQ(system.Get("existing-key", data.data(), data.size(), 0), BIO_OK);
    EXPECT_EQ(std::string(data.begin(), data.end()), value);
    EXPECT_EQ(system.Exist("existing-key"), BIO_OK);
    UbsioKvObjectStat info{};
    ASSERT_EQ(system.StatWithSession("existing-key", info), BIO_OK);
    EXPECT_EQ(info.size, value.size());
    EXPECT_EQ(std::string(info.sessionId, info.sessionLen), session);
    ASSERT_EQ(system.PutWithSession({"existing-key", "new", 3, "sid", 3, 0}), BIO_OK);
    ASSERT_EQ(system.StatWithSession("existing-key", info), BIO_OK);
    EXPECT_EQ(std::string(info.sessionId, info.sessionLen), "sid");
    EXPECT_EQ(system.Delete("existing-key"), BIO_OK);
    EXPECT_EQ(system.Exist("existing-key"), BIO_NOT_EXISTS);
    EXPECT_TRUE(events.empty());
}

TEST_F(TestSharedSystem, shared_initialization_uses_only_the_root_path)
{
    auto options = MakeCConfig();
    options.localConfig.slotIndex = DEVICE_SIZE;
    options.localConfig.deviceCount = 0;
    options.localConfig.evictionPolicy = nullptr;
    options.localConfig.checkIntervalSeconds = 0;
    options.localConfig.capacityInGb = INT32_MAX;
    options.localConfig.highWaterLevel = 0;
    UfsInitUnderFsConfig(options);
    EXPECT_EQ(UfsSetLocalMetaEventCallback(nullptr, nullptr), BIO_INVALID_PARAM);
    ASSERT_EQ(system.Init(), BIO_OK);
    EXPECT_EQ(system.mRootPath, root);
    EXPECT_EQ(system.mEvictionPolicy, nullptr);
    EXPECT_FALSE(system.mEvictionThread.joinable());
}

TEST_F(TestSharedSystem, shared_put_uses_posix_data_without_eviction)
{
    MockFileSystemCapacity(1);
    Start();
    ASSERT_EQ(system.Put("key", "sharedvalue", 11), BIO_OK);
    std::string path;
    ASSERT_EQ(system.BuildFilePathForKey("key", path), BIO_OK);
    struct stat fileStat {
    };
    ASSERT_EQ(stat(path.c_str(), &fileStat), 0);
    EXPECT_EQ(fileStat.st_size, 11 + SHARED_FIXED_TAIL);
    std::ifstream file(path, std::ios::binary);
    char stored[11]{};
    ASSERT_TRUE(file.read(stored, sizeof(stored)));
    EXPECT_EQ(std::string(stored, sizeof(stored)), "sharedvalue");
    SharedSystem peer;
    ASSERT_EQ(peer.Init(), BIO_OK);
    char value[11]{};
    ASSERT_EQ(peer.Get("key", value, sizeof(value), 0), BIO_OK);
    EXPECT_EQ(std::string(value, sizeof(value)), "sharedvalue");
    EXPECT_TRUE(Usage().files == 0);
    EXPECT_FALSE(system.mEvictionThread.joinable());
    peer.Stop();
}

TEST_F(TestSharedSystem, failed_write_keeps_published_value)
{
    Start();
    ASSERT_EQ(system.Put("key", "old", 3), BIO_OK);
    unlinkAttempts = 0;
    MOCKER(unlink).stubs().will(invoke(ObserveUnlink));
    MOCKER(pwritev).expects(once()).will(invoke(FailedWrite));
    MOCKER(fstatvfs).expects(never());
    EXPECT_EQ(system.Put("key", "new-value", 9), BIO_UFS_IOERR);
    EXPECT_EQ(unlinkAttempts, 1U);
    char value[3]{};
    ASSERT_EQ(system.Get("key", value, sizeof(value), 0), BIO_OK);
    EXPECT_EQ(std::string(value, sizeof(value)), "old");
    FileSystem::ObjStat status{};
    ASSERT_EQ(system.Stat("key", status), BIO_OK);
    EXPECT_EQ(status.size, 3U);
    EXPECT_TRUE(Usage().files == 0);
    EXPECT_EQ(Usage().usedBytes, 0U);
    EXPECT_EQ(Usage().reservedBytes, 0U);
    EXPECT_TRUE(events.empty());
}

TEST_F(TestSharedSystem, enospc_write_returns_without_local_space_queries_or_retry)
{
    Start();
    writeAttempts = 0;
    MOCKER(fstatvfs).expects(never());
    MOCKER(pwritev).expects(once()).will(invoke(FailedWrite));
    EXPECT_EQ(system.Put("key", "firstsecond", 11), BIO_UFS_IOERR);
    EXPECT_EQ(writeAttempts, 1U);
    EXPECT_EQ(Usage().reservedBytes, 0U);
    EXPECT_EQ(Usage().files, 0U);
}

TEST_F(TestSharedSystem, failed_publication_keeps_published_value_and_cleans_the_temporary_file)
{
    Start();
    ASSERT_EQ(system.Put("key", "old", 3), BIO_OK);
    unlinkAttempts = 0;
    MOCKER(unlink).stubs().will(invoke(ObserveUnlink));
    MOCKER(rename).stubs().will(returnValue(-1));
    EXPECT_EQ(system.Put("key", "new-value", 9), BIO_UFS_IOERR);
    EXPECT_EQ(unlinkAttempts, 1U);
    char value[3]{};
    ASSERT_EQ(system.Get("key", value, sizeof(value), 0), BIO_OK);
    EXPECT_EQ(std::string(value, sizeof(value)), "old");
    FileSystem::ObjStat status{};
    ASSERT_EQ(system.Stat("key", status), BIO_OK);
    EXPECT_EQ(status.size, 3U);
    EXPECT_EQ(Usage().files, 0U);
    EXPECT_TRUE(events.empty());
}

TEST_F(TestSharedSystem, shared_session_survives_restart_and_reads_stop_at_value_end)
{
    Start();
    const std::string key(LOCAL_FILE_MAX_KEY_SIZE, 'k');
    const std::string session(UBSIO_KV_MAX_SESSION_BYTES, 's');
    const UbsioKvObjectPut request{key.c_str(), "abc", 3, session.data(), static_cast<uint32_t>(session.size()), 0};
    ASSERT_EQ(system.PutWithSession(request), BIO_OK);
    system.Stop();
    SharedSystem peer;
    ASSERT_EQ(peer.Init(), BIO_OK);
    UbsioKvObjectStat info{};
    ASSERT_EQ(peer.StatWithSession(key.c_str(), info), BIO_OK);
    EXPECT_EQ(info.size, request.size);
    EXPECT_EQ(std::string(info.sessionId, info.sessionLen), session);
    char data[8] = {};
    size_t got = 0;
    ASSERT_EQ(peer.GetWithRealLen(key.c_str(), data, sizeof(data), 1, got), BIO_OK);
    EXPECT_EQ(std::string(data, got), "bc");
    EXPECT_EQ(data[2], '\0');
    EXPECT_EQ(peer.Get(key.c_str(), data, sizeof(data), 0), BIO_READ_EXCEED);
    EXPECT_EQ(peer.GetWithRealLen(key.c_str(), data, 1, request.size, got), BIO_READ_EXCEED);
    EXPECT_EQ(peer.PutWithSession({key.c_str(), "x", 1, "s", UBSIO_KV_MAX_SESSION_BYTES + 1, 0}), BIO_INVALID_PARAM);
    ASSERT_EQ(peer.Put(key.c_str(), "x", 1), BIO_OK);
    ASSERT_EQ(peer.StatWithSession(key.c_str(), info), BIO_OK);
    EXPECT_EQ(info.size, 1U);
    EXPECT_EQ(info.sessionLen, 0U);
    peer.Stop();
}

TEST_F(TestSharedSystem, invalid_v1_footer_returns_error_for_session_query)
{
    Start();
    ASSERT_EQ(system.PutWithSession({"key", "abc", 3, "sid", 3, 0}), BIO_OK);
    std::string path;
    ASSERT_EQ(system.BuildFilePathForKey("key", path), BIO_OK);
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(file.seekp(-1, std::ios::end).put(static_cast<char>(0xff)));
    file.close();
    UbsioKvObjectStat info{};
    EXPECT_EQ(system.StatWithSession("key", info), BIO_UFS_IOERR);
    EXPECT_EQ(info.sessionLen, 0U);
}

TEST_F(TestLocalEviction, session_arguments_use_ordinary_local_file_format)
{
    Start();
    const std::string session(UBSIO_KV_MAX_SESSION_BYTES + 1, 'x');
    __attribute__((aligned(LOCAL_FILE_IO_ALIGNMENT))) const char value[] = "abc";
    const size_t valueSize = sizeof(value) - 1;
    const UbsioKvObjectPut request{"key", value, valueSize, session.data(), static_cast<uint32_t>(session.size()), 0};
    ASSERT_EQ(system.PutWithSession(request), BIO_OK);
    UbsioKvObjectStat info{};
    ASSERT_EQ(system.StatWithSession("key", info), BIO_OK);
    EXPECT_EQ(info.size, valueSize);
    EXPECT_EQ(info.sessionLen, 0U);
    std::string path;
    ASSERT_EQ(BuildTestFilePath(system, "key", path), BIO_OK);
    struct stat status {
    };
    ASSERT_EQ(stat(path.c_str(), &status), 0);
    EXPECT_EQ(status.st_size, FileBytes("key", valueSize));
}

} // namespace
