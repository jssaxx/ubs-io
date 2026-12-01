/* Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
 * ubs-io is licensed under the Mulan PSL v2. */
#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <string>
#include <vector>
#include <dlfcn.h>
#include <unistd.h>
#include "test_common.h"
#include "ubsio_kvc.h"

extern "C" void FakeBioSetUnderFsType(BioUnderFsType type);

using namespace ock::ubsio;
using namespace ock::ubsio::nds;

namespace {
constexpr size_t SECTOR_SIZE = 512;
struct alignas(SECTOR_SIZE) Sector {
    std::array<char, SECTOR_SIZE> bytes{};
};

class NdsLocalReadTest : public KvTest {
protected:
    void SetUp() override
    {
        KvTest::SetUp();
        unsetenv("UBSIO_NDS_SKIP_MEM_REGISTER");
        char name[] = "./ubsio-nds-ut-XXXXXX";
        file = mkstemp(name);
        ASSERT_GE(file, 0);
        path = name;
        for (size_t i = 0; i < source.size(); ++i) {
            source[i] = static_cast<char>(i % 251);
        }
        ASSERT_EQ(write(file, source.data(), source.size()), static_cast<ssize_t>(source.size()));

        FakeBioSetUnderFsType(BIO_UNDERFS_LOCAL);
        FakeBioSetResult("ubsio.nds.enabled", 1);
        FakeBioSetResult("localFileSlot", 1);
        underfs = dlopen("libbio_underfs.so", RTLD_NOW | RTLD_LOCAL);
        ASSERT_NE(underfs, nullptr);
        ASSERT_EQ(DlBioSdkApi::LoadLibrary(), UBSIO_KVC_OK);
        ASSERT_EQ(DlBioSdkApi::KvBioInit(), UBSIO_KVC_OK);
    }

    void TearDown() override
    {
        KvTest::TearDown();
        unsetenv("UBSIO_NDS_SKIP_MEM_REGISTER");
        if (underfs != nullptr) {
            dlclose(underfs);
        }
        if (file >= 0) {
            close(file);
            unlink(path.c_str());
        }
    }

    void Read(const LocalFileRead *items, size_t count, int *results)
    {
        const std::vector<int> fds(count, file);
        const std::vector<uint64_t> devices(count, 0);
        std::fill_n(results, count, UBSIO_KVC_OK);
        NdsManager::Instance().ReadLocalFiles(items, fds.data(), devices.data(), count, results);
    }

    int file{-1};
    void *underfs{nullptr};
    std::string path;
    std::array<char, 2 * SECTOR_SIZE> source{};
};

TEST_F(NdsLocalReadTest, RequiresNdsEnabledOnLocalStorage)
{
    FakeBioSetResult("ubsio.nds.enabled", 0);
    EXPECT_EQ(NdsManager::Instance().Initialize(0), UBSIO_KVC_NO_NDS);
    FakeBioSetResult("ubsio.nds.enabled", 1);
    FakeBioSetUnderFsType(BIO_UNDERFS_SHARED);
    EXPECT_EQ(NdsManager::Instance().Initialize(0), UBSIO_KVC_NO_NDS);
    EXPECT_EQ(FakeNdsGetCallCount("nds_init"), 0);
}

TEST_F(NdsLocalReadTest, InitializesWithDriverUapiVersionOneDotTwo)
{
    FakeNdsSetResult("nds_init_version", (1 << 8) | 2);
    EXPECT_EQ(NdsManager::Instance().Initialize(0), UBSIO_KVC_OK);
}

TEST_F(NdsLocalReadTest, BatchReadsRegisteredAndScatteredBuffers)
{
    auto &manager = NdsManager::Instance();
    ASSERT_EQ(manager.Initialize(0), UBSIO_KVC_OK);
    std::array<Sector, 3> outputs{};
    for (auto &output : outputs) {
        ASSERT_EQ(manager.RegisterMemory(output.bytes.data(), output.bytes.size()), UBSIO_KVC_OK);
    }
    void *const single[] = {outputs[0].bytes.data()};
    void *const scatter[] = {outputs[1].bytes.data(), outputs[2].bytes.data()};
    const size_t lengths[] = {SECTOR_SIZE, SECTOR_SIZE};
    const LocalFileRead items[]{{single, lengths, 1, 0}, {scatter, lengths, 2, 0}};
    int results[2]{};
    Read(items, 2, results);

    EXPECT_EQ(results[0], UBSIO_KVC_OK);
    EXPECT_EQ(results[1], UBSIO_KVC_OK);
    EXPECT_TRUE(std::equal(outputs[0].bytes.begin(), outputs[0].bytes.end(), source.begin()));
    EXPECT_TRUE(std::equal(outputs[1].bytes.begin(), outputs[1].bytes.end(), source.begin()));
    EXPECT_TRUE(std::equal(outputs[2].bytes.begin(), outputs[2].bytes.end(), source.begin() + SECTOR_SIZE));
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_submit"), 1);
    EXPECT_EQ(FakeNdsGetCallCount("nds_submit_registered"), 2);
    EXPECT_EQ(FakeNdsGetCallCount("nds_submit_unregistered"), 0);
    EXPECT_EQ(manager.UnRegisterMemory(outputs[0].bytes.data(), SECTOR_SIZE), UBSIO_KVC_OK);
}

TEST_F(NdsLocalReadTest, RejectsShortReadsAndNegativeCompletions)
{
    auto &manager = NdsManager::Instance();
    ASSERT_EQ(manager.Initialize(0), UBSIO_KVC_OK);
    Sector outputs[2];
    ASSERT_EQ(manager.RegisterMemory(outputs, sizeof(outputs)), UBSIO_KVC_OK);
    void *const buffers[] = {outputs[0].bytes.data(), outputs[1].bytes.data()};
    const size_t lengths[] = {SECTOR_SIZE, SECTOR_SIZE};
    const LocalFileRead items[]{{buffers, lengths, 1, 0}, {buffers, lengths, 2, 0}};
    int results[2]{};

    ASSERT_EQ(ftruncate(file, SECTOR_SIZE), 0);
    Read(items, 2, results);
    EXPECT_EQ(results[0], UBSIO_KVC_OK);
    EXPECT_EQ(results[1], UBSIO_KVC_ERR);
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_destroy_ctx"), 1);
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_new_ctx"), 2);

    ASSERT_EQ(ftruncate(file, 0), 0);
    Read(items, 1, results);
    EXPECT_EQ(results[0], UBSIO_KVC_ERR);
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_destroy_ctx"), 2);
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_new_ctx"), 3);

    FakeNdsSetResult("nds_io_completion", -EIO);
    Read(items, 1, results);
    EXPECT_EQ(results[0], UBSIO_KVC_ERR);

    FakeNdsSetResult("nds_io_completion", -EOPNOTSUPP);
    Read(items, 1, results);
    EXPECT_EQ(results[0], UBSIO_KVC_NO_NDS);
    EXPECT_EQ(manager.UnRegisterMemory(outputs, sizeof(outputs)), UBSIO_KVC_OK);
}

TEST_F(NdsLocalReadTest, SplitsLargeBatchesAndReusesTheContextWithoutMemoryRegistration)
{
    ASSERT_EQ(setenv("UBSIO_NDS_SKIP_MEM_REGISTER", "1", 1), 0);
    auto &manager = NdsManager::Instance();
    ASSERT_EQ(manager.Initialize(0), UBSIO_KVC_OK);
    constexpr size_t count = NDS_MAX_IO_DEPTH + 1;
    std::vector<Sector> outputs(count);
    std::vector<void *> addresses(count);
    std::vector<LocalFileRead> items(count);
    std::vector<int> results(count);
    const size_t length = SECTOR_SIZE;
    ASSERT_EQ(manager.RegisterMemory(outputs.data(), sizeof(Sector) * outputs.size()), UBSIO_KVC_OK);
    for (size_t i = 0; i < count; ++i) {
        addresses[i] = outputs[i].bytes.data();
        items[i] = {&addresses[i], &length, 1, 0};
    }
    Read(items.data(), items.size(), results.data());
    EXPECT_TRUE(std::all_of(results.begin(), results.end(), [](int result) { return result == UBSIO_KVC_OK; }));
    EXPECT_TRUE(std::all_of(outputs.begin(), outputs.end(), [this](const Sector &output) {
        return std::equal(output.bytes.begin(), output.bytes.end(), source.begin());
    }));
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_submit"), 2);

    int result = UBSIO_KVC_ERR;
    Read(items.data(), 1, &result);
    EXPECT_EQ(result, UBSIO_KVC_OK);
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_new_ctx"), 1);
    EXPECT_EQ(FakeNdsGetCallCount("nds_register_fs"), 1);
    EXPECT_EQ(FakeNdsGetCallCount("nds_register_mem"), 0);
    EXPECT_EQ(FakeNdsGetCallCount("nds_submit_registered"), 0);
    EXPECT_EQ(manager.UnInitialize(), UBSIO_KVC_OK);
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_destroy_ctx"), 1);
}

TEST_F(NdsLocalReadTest, ReadsTheOwnersFileThroughHostWhenDirectIoIsUnavailable)
{
    ASSERT_EQ(ACLApi::LoadLibrary(), UBSIO_KVC_OK);
    ASSERT_EQ(NdsManager::Instance().Initialize(0), UBSIO_KVC_OK);
    constexpr uint8_t ownerSlot = 3;
    const std::string missing = path + ".missing";
    const char *keys[] = {path.c_str(), missing.c_str()};
    const uint8_t slots[] = {ownerSlot, ownerSlot};
    Sector present, absent;
    void *const presentAddress[] = {present.bytes.data()};
    void *const absentAddress[] = {absent.bytes.data()};
    void *const *buffers[] = {presentAddress, absentAddress};
    const size_t length = SECTOR_SIZE;
    const size_t *lengths[] = {&length, &length};
    const uint32_t iovCounts[] = {1, 1};
    int results[2]{};
    FakeBioSetResult("UfsResolveFilePath", ownerSlot - 1);
    FakeNdsSetResult("nds_register_fs", -EOPNOTSUPP);
    ASSERT_EQ(UbsioKvCacheBatchGetDirect(keys, 2, slots, buffers, lengths, iovCounts, results), UBSIO_KVC_OK);
    EXPECT_EQ(results[0], RET_CACHE_OK);
    EXPECT_EQ(results[1], RET_CACHE_NOT_FOUND);
    EXPECT_TRUE(std::equal(present.bytes.begin(), present.bytes.end(), source.begin()));
    EXPECT_EQ(FakeAclGetCallCount("aclrtMemcpy"), 1);
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_submit"), 0);
}

class NdsFacadeTest : public NdsLocalReadTest {
protected:
    void SetUp() override
    {
        NdsLocalReadTest::SetUp();
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(ndsFileDriverOpen(), 0);
        NDSfileDescr_t desc{NDS_FILE_HANDLE_TYPE_OPAQUE_FD, {file}};
        ASSERT_EQ(ndsFileHandleRegister(&handle, &desc), 0);
    }

    void TearDown() override
    {
        if (batch != nullptr) {
            EXPECT_EQ(ndsFileBatchIODestroy(batch), 0);
        }
        if (handle != nullptr) {
            ndsFileHandleDeregister(handle);
        }
        EXPECT_EQ(ndsFileDriverClose(), 0);
        NdsLocalReadTest::TearDown();
    }

    NDSfileHandle_t handle{nullptr};
    NDSfileBatchHandle_t batch{nullptr};
};

TEST_F(KvTest, NdsFacadeReportsDriverUapiVersion)
{
    constexpr int driverVersion = (1 << 8) | 2;
    FakeNdsSetResult("nds_init_version", driverVersion);
    ASSERT_EQ(ndsFileDriverOpen(), 0);
    int version = 0;
    EXPECT_EQ(ndsFileGetVersion(&version), 0);
    EXPECT_EQ(version, driverVersion);
    EXPECT_EQ(ndsFileDriverClose(), 0);
}

TEST_F(NdsFacadeTest, RejectsAnIovSpanningAdjacentRegisteredRanges)
{
    ASSERT_EQ(ndsFileBatchIOSetUp(&batch, 1), 0);
    Sector outputs[2];
    ASSERT_EQ(ndsFileBufRegister(&outputs[0], sizeof(Sector), 0), 0);
    ASSERT_EQ(ndsFileBufRegister(&outputs[1], sizeof(Sector), 0), 0);
    NDSfileIOVec_t vector{outputs, sizeof(outputs)};
    const NDSfileIOParams_t request{&vector, 0, 0, 1, handle, NDS_FILE_READ, nullptr};

    EXPECT_EQ(ndsFileBatchIOSubmit(batch, 1, &request, NDS_FILE_IO_REGISTERED_MEM), -ERANGE);
    EXPECT_EQ(FakeNdsGetCallCount("nds_io_submit"), 0);
    EXPECT_EQ(ndsFileBufDeregister(&outputs[0]), 0);
    EXPECT_EQ(ndsFileBufDeregister(&outputs[1]), 0);
}

TEST_F(NdsFacadeTest, SyncReadWriteReportsFullShortAndFailedTransfers)
{
    Sector output[2];
    const auto sectorBytes = static_cast<ssize_t>(SECTOR_SIZE);
    EXPECT_EQ(ndsFileRead(handle, output, sizeof(output), 0, 0), 2 * sectorBytes);
    ASSERT_EQ(ftruncate(file, SECTOR_SIZE), 0);
    EXPECT_EQ(ndsFileRead(handle, output, sizeof(output), 0, 0), sectorBytes);
    EXPECT_EQ(ndsFileRead(handle, output, sizeof(output), SECTOR_SIZE, 0), 0);
    EXPECT_EQ(ndsFileWrite(handle, output, sizeof(output), 0, 0), 2 * sectorBytes);

    FakeNdsSetResult("nds_io_completion", 0);
    EXPECT_EQ(ndsFileWrite(handle, output, sizeof(output), 0, 0), 0);
    FakeNdsSetResult("nds_io_completion", sectorBytes);
    EXPECT_EQ(ndsFileWrite(handle, output, sizeof(output), 0, 0), sectorBytes);

    FakeNdsSetResult("nds_io_completion", -ENOSPC);
    EXPECT_EQ(ndsFileWrite(handle, output, sizeof(output), 0, 0), -ENOSPC);
    EXPECT_EQ(ndsFileRead(handle, output, static_cast<size_t>(SSIZE_MAX) + 1, 0, 0), -EINVAL);
}

TEST_F(NdsFacadeTest, BatchReturnsCookiesAndNativeCompletionResults)
{
    ASSERT_EQ(ndsFileBatchIOSetUp(&batch, 1), 0);
    Sector output[2];
    NDSfileIOVec_t vectors[] = {{&output[0], SECTOR_SIZE}, {&output[1], SECTOR_SIZE}};
    const NDSfileIOParams_t requests[] = {
        {vectors, 0, 0, 2, handle, NDS_FILE_READ, &output[0]},
        {vectors, 0, 0, 1, handle, NDS_FILE_READ, nullptr},
    };

    FakeNdsSetResult("nds_io_completion", 0);
    FakeNdsSetResult("nds_io_submit", 1);
    ASSERT_EQ(ndsFileBatchIOSubmit(batch, 2, requests, 0), 1);
    FakeNdsSetResult("nds_io_completion", -EBADF);
    ASSERT_EQ(ndsFileBatchIOSubmit(batch, 1, requests + 1, 0), 1);

    NDSfileIOEvents_t events[2]{};
    unsigned count = 2;
    ASSERT_EQ(ndsFileBatchIOGetStatus(batch, 1, &count, events, nullptr), 0);
    ASSERT_EQ(count, 2u);
    EXPECT_EQ(events[0].cookie, &output[0]);
    EXPECT_EQ(events[0].status, NDS_FILE_COMPLETE);
    EXPECT_EQ(events[0].ret, 0);
    EXPECT_EQ(events[1].cookie, nullptr);
    EXPECT_EQ(events[1].status, NDS_FILE_FAILED);
    EXPECT_EQ(events[1].ret, -EBADF);

    FakeNdsSetResult("nds_io_submit", -EIO);
    EXPECT_EQ(ndsFileBatchIOSubmit(batch, 2, requests, 0), -EIO);
    FakeNdsSetResult("nds_io_submit", 2);
    FakeNdsSetResult("nds_io_completion", SECTOR_SIZE);
    ASSERT_EQ(ndsFileBatchIOSubmit(batch, 2, requests, 0), 2);
    ASSERT_EQ(ndsFileBatchIOGetStatus(batch, 1, &count, events, nullptr), 0);
    ASSERT_EQ(count, 2u);
    EXPECT_EQ(events[0].cookie, &output[0]);
    EXPECT_EQ(events[0].status, NDS_FILE_COMPLETE);
    EXPECT_EQ(events[0].ret, static_cast<ssize_t>(SECTOR_SIZE));
    EXPECT_EQ(events[1].cookie, nullptr);
    EXPECT_EQ(events[1].status, NDS_FILE_COMPLETE);
    EXPECT_EQ(events[1].ret, static_cast<ssize_t>(SECTOR_SIZE));
}
} // namespace
