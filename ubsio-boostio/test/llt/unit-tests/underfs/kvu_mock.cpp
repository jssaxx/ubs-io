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

/*
 * kvu UT 内存设备（DEBUG_UT 构建生效）：
 * 以 std::map 提供进程内“哑设备”——存储整对象字节串、不解析任何对象格式，但复刻
 * SNIA 语义约束（key 4~255B、value<=max、retrieve offset 512 对齐强校验、store=upsert、
 * delete 缺键报错）并记录对象元数据（写入时刻，对齐 libkvapi_sim 第 17 符号语义），
 * 逼真实代码路径生效。位于测试树（bio_test 经 aux_source_directory 自动纳入，随 UT
 * 用例同目录，夹具辅助声明于同目录 kvu_mock.h），产品构建不编译本文件；设备层的
 * 编译期选择见 kvu_store.cpp 与 kvu_internal.h（UT 用本文件替换 kvu_driver.cpp，
 * 产品与 UT 共享同一份薄透传编排）。
 * 多设备：按 device 注册键区分设备（对齐 libkvapi_sim 的设备注册表），每个设备有独立的
 * 存储；同一设备名可被多个 kvu_ctx 共享打开（打开引用计数供用例断言初始化失败的回滚）。
 * 故障注入（夹具按设备名设置，供用例覆盖失败路径）：打开失败、迭代器创建失败、
 * 迭代器中途出错、元数据查询出错、设备 key 上限不足。
 * 设备能力默认 64 MiB（对齐 UBSIO 单对象上限），同源环境变量 KVSIM_MAX_VALUE_LEN
 * 在 UT 内同样生效（可用于构造“设备值上限不足”的拒绝路径）。
 */

#ifdef DEBUG_UT

#include "kvu_mock.h"
#include "kvu/kvu_internal.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <vector>

#include "bio_log.h"

namespace ock {
namespace bio {
namespace kvu {
namespace {
constexpr uint32_t KVU_MOCK_MAX_VALUE_DEFAULT = 67108864; /* 64 MiB：对齐虚拟对象存储默认 */

/* 设备值上限：与 sim 同源的环境变量 KVSIM_MAX_VALUE_LEN（UT 复用同一开关） */
uint32_t MockMaxValueLen()
{
    const char *env = getenv("KVSIM_MAX_VALUE_LEN");
    if (env != nullptr && env[0] != '\0') {
        unsigned long long v = strtoull(env, nullptr, 10);
        if (v >= 1024 && v <= UINT32_MAX) { /* 不可信输入校验：[1KiB, uint32 上限]（SNIA 值长字段） */
            return static_cast<uint32_t>(v);
        }
    }
    return KVU_MOCK_MAX_VALUE_DEFAULT;
}

/* 单 keyspace 存储：整对象字节串 + 写入时刻（对象元数据，哑设备语义） */
struct MockEntry {
    std::vector<uint8_t> value;
    uint64_t mtime{0}; /* 写入时刻（秒，store 时记录，对齐第 17 符号语义） */
};

struct MockStore {
    std::mutex lock;
    std::map<std::string, MockEntry> kv;
};

struct MockDevice {
    std::string name; /* 设备 URI（注册键，故障注入按名字匹配） */
    MockStore store; /* kvu 独占单 keyspace，keyspace 名仅作注册 */
    std::string keyspace;
    uint32_t openRefs{0}; /* 打开引用计数（gMockDevMutex 保护；用例断言初始化回滚） */
};

std::mutex gMockDevMutex;
std::map<std::string, MockDevice *> gMockDevs; /* device URI → 设备（多设备：按注册键区分，对齐 sim 的 gDevices） */
std::set<std::string> gMockFailOpen;              /* 夹具注入：打开即失败的设备名 */
std::set<std::string> gMockFailIterCreate;        /* 夹具注入：创建迭代器即失败的设备名 */
std::map<std::string, uint32_t> gMockFailIterNext; /* 夹具注入：迭代器成功返回 N 条记录后出错 */
std::set<std::string> gMockFailMeta;              /* 夹具注入：元数据查询出错的设备名 */
std::map<std::string, uint32_t> gMockMaxKeyLen;   /* 夹具注入：设备上报的 key 上限 */
std::atomic<uint64_t> gMockOpenTotal{0}; /* 进程内累计成功打开次数（不随复位清零） */
std::atomic<uint32_t> gMockLiveIters{0}; /* 已创建且尚未销毁的迭代器个数 */

MockDevice *FindMockDev(const std::string &device)
{
    auto it = gMockDevs.find(device);
    return it != gMockDevs.end() ? it->second : nullptr;
}

void *MockMalloc(size_t size)
{
    if (size == 0) {
        return nullptr;
    }
    void *p = nullptr;
    if (posix_memalign(&p, 4096, (size + 4095) / 4096 * 4096) != 0) { /* 对齐分配，对齐真实语义 */
        return nullptr;
    }
    return p;
}

void MockFree(void *ptr)
{
    free(ptr);
}

/* ---- SNIA 语义约束的哑设备实现 ---- */

int MockStoreOp(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, const uint8_t *val,
                uint32_t valLen)
{
    (void)ks;
    auto *device = static_cast<MockDevice *>(dev);
    /* SNIA key 长度 4~255 校验：不足 4 字节的设备侧拒绝，逼 kvu 的 '\0' 右填充路径真实生效
     * （行为保真） */
    if (key == nullptr || keyLen < KVU_DEV_KEY_MIN || keyLen > KVS_KEY_MAX_LEN) {
        return BIO_INVALID_PARAM;
    }
    if (valLen > MockMaxValueLen()) {
        return BIO_UFS_IOERR; /* value 超设备上限（设备能力路径） */
    }
    std::lock_guard<std::mutex> guard(device->store.lock);
    std::string k(reinterpret_cast<const char *>(key), keyLen);
    MockEntry e;
    e.value.assign(val, val + valLen);
    e.mtime = static_cast<uint64_t>(time(nullptr)); /* 写入时刻（对象元数据） */
    device->store.kv[k] = e;                        /* upsert（覆盖时 mtime 随之更新） */
    return BIO_OK;
}

int MockRetrieveOp(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, uint8_t *buf,
                   uint32_t bufCap, uint32_t *outLen, uint64_t off)
{
    (void)ks;
    auto *device = static_cast<MockDevice *>(dev);
    if (key == nullptr || keyLen < KVU_DEV_KEY_MIN || keyLen > KVS_KEY_MAX_LEN) {
        return BIO_INVALID_PARAM;
    }
    /* SNIA offset 512 对齐强校验——逼 kvu 的 align-down + bounce buffer 路径真实执行
     * （行为保真） */
    if ((off % KVU_SNIA_ALIGN) != 0) {
        return BIO_INVALID_PARAM;
    }
    std::lock_guard<std::mutex> guard(device->store.lock);
    std::string k(reinterpret_cast<const char *>(key), keyLen);
    auto it = device->store.kv.find(k);
    if (it == device->store.kv.end()) {
        return BIO_NOT_EXISTS;
    }
    const std::vector<uint8_t> &v = it->second.value;
    if (off >= v.size()) {
        *outLen = 0; /* 请求区间在对象外：截断为 0（设备语义） */
        return BIO_OK;
    }
    uint64_t avail = v.size() - off;
    uint64_t n = bufCap < avail ? bufCap : avail;
    memcpy(buf, v.data() + off, n);
    *outLen = static_cast<uint32_t>(n);
    return BIO_OK;
}

int MockDeleteOp(void *dev, void *ks, const uint8_t *key, uint32_t keyLen)
{
    (void)ks;
    auto *device = static_cast<MockDevice *>(dev);
    if (key == nullptr || keyLen < KVU_DEV_KEY_MIN || keyLen > KVS_KEY_MAX_LEN) {
        return BIO_INVALID_PARAM;
    }
    std::lock_guard<std::mutex> guard(device->store.lock);
    std::string k(reinterpret_cast<const char *>(key), keyLen);
    auto it = device->store.kv.find(k);
    if (it == device->store.kv.end()) {
        return BIO_NOT_EXISTS; /* kvs_delete_error 语义 */
    }
    device->store.kv.erase(it);
    return BIO_OK;
}

/* 对象元数据查询（对齐 libkvapi_sim 第 17 符号 kvsim_get_kvp_meta 语义） */
int MockGetMeta(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, uint64_t *size,
                uint64_t *mtime)
{
    (void)ks;
    auto *device = static_cast<MockDevice *>(dev);
    if (key == nullptr || keyLen < KVU_DEV_KEY_MIN || keyLen > KVS_KEY_MAX_LEN) {
        return BIO_INVALID_PARAM;
    }
    {
        std::lock_guard<std::mutex> guard(gMockDevMutex);
        if (gMockFailMeta.count(device->name) != 0) {
            return BIO_UFS_IOERR; /* 夹具注入的元数据查询出错 */
        }
    }
    std::lock_guard<std::mutex> guard(device->store.lock);
    std::string k(reinterpret_cast<const char *>(key), keyLen);
    auto it = device->store.kv.find(k);
    if (it == device->store.kv.end()) {
        return BIO_NOT_EXISTS;
    }
    *size = it->second.value.size();
    *mtime = it->second.mtime;
    return BIO_OK;
}

/* 全量迭代：快照 + key 字节序排序（确定性输出，利于同例多层复跑比对） */
struct MockIter {
    std::vector<std::string> keys;
    size_t pos{0};
    uint32_t failAfter{UINT32_MAX}; /* 夹具注入：成功返回 N 条记录后出错 */
};

int MockIterCreate(void *dev, void *ks, void **iter)
{
    (void)ks;
    auto *device = static_cast<MockDevice *>(dev);
    MockIter *it = nullptr;
    {
        std::lock_guard<std::mutex> guard(gMockDevMutex);
        if (gMockFailIterCreate.count(device->name) != 0) {
            return BIO_UFS_IOERR; /* 夹具注入的创建迭代器失败 */
        }
        it = new (std::nothrow) MockIter();
        if (it == nullptr) {
            return BIO_ALLOC_FAIL;
        }
        auto fault = gMockFailIterNext.find(device->name);
        if (fault != gMockFailIterNext.end()) {
            it->failAfter = fault->second;
        }
    }
    std::lock_guard<std::mutex> guard(device->store.lock);
    for (const auto &kv : device->store.kv) {
        it->keys.push_back(kv.first); /* std::map 已按字节序有序 */
    }
    gMockLiveIters++;
    *iter = it;
    return BIO_OK;
}

int MockIterNext(void *dev, void *iter, uint8_t *keyBuf, uint32_t keyBufCap, uint32_t *keyLen)
{
    (void)dev;
    auto *it = static_cast<MockIter *>(iter);
    if (it->pos >= it->keys.size()) {
        return BIO_NOT_EXISTS; /* 枚举结束（与 driver 一致的自洽 ABI） */
    }
    if (it->pos >= it->failAfter) {
        return BIO_UFS_IOERR; /* 夹具注入的迭代器出错（未到枚举结束即失败） */
    }
    const std::string &k = it->keys[it->pos];
    uint32_t need = sizeof(uint32_t) + static_cast<uint32_t>(k.size());
    if (need > keyBufCap) {
        return BIO_UFS_IOERR;
    }
    /* TLV：[uint32 klen][key bytes]（小端，与 driver 解析一致） */
    uint32_t klen = static_cast<uint32_t>(k.size());
    memcpy(keyBuf, &klen, sizeof(uint32_t));
    memcpy(keyBuf + sizeof(uint32_t), k.data(), k.size());
    *keyLen = need;
    it->pos++;
    return BIO_OK;
}

int MockIterDestroy(void *dev, void *iter)
{
    (void)dev;
    delete static_cast<MockIter *>(iter);
    gMockLiveIters--;
    return BIO_OK;
}

const KvuDevOps gKvuMockOps = {MockStoreOp,  MockRetrieveOp, MockDeleteOp, MockIterCreate,
                               MockIterNext, MockIterDestroy, MockGetMeta, MockMalloc,
                               MockFree};
} // namespace

BResult KvuDevOpenMock(const kvu_params_t *p, const char *device, KvuDevHdl *hdl)
{
    (void)p->libPath; /* UT 无外部库依赖（不依赖 libkvapi） */
    if (device == nullptr || device[0] == '\0') {
        return BIO_INVALID_PARAM;
    }
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    if (gMockFailOpen.count(std::string(device)) != 0) {
        return BIO_UFS_IOERR; /* 夹具注入的打开失败（对齐 sim 的 KVS_ERR_DEV_OPENED 等打开错误） */
    }
    MockDevice *dev = FindMockDev(device);
    if (dev == nullptr) {
        dev = new (std::nothrow) MockDevice();
        if (dev == nullptr) {
            return BIO_ALLOC_FAIL;
        }
        dev->name = device;
        dev->keyspace = p->keyspace != nullptr ? p->keyspace : "ubsio";
        gMockDevs[device] = dev;
    }
    dev->openRefs++;
    gMockOpenTotal++;
    hdl->dev = dev;
    hdl->ks = dev; /* 单 keyspace：ks 与 dev 同源（kvu 独占） */
    hdl->ops = &gKvuMockOps;
    hdl->maxValLen = MockMaxValueLen();
    /* 设备 key 上限默认 SNIA 硬上限；夹具可按设备名注入更低的上限（能力校验失败路径） */
    hdl->maxKeyLen = KVS_KEY_MAX_LEN;
    auto capability = gMockMaxKeyLen.find(device);
    if (capability != gMockMaxKeyLen.end()) {
        hdl->maxKeyLen = capability->second;
    }
    return BIO_OK;
}

void KvuDevCloseMock(KvuDevHdl *hdl)
{
    if (hdl == nullptr) {
        return;
    }
    /* mock 设备保持进程内生命周期：UT 复用同一设备实例直至进程退出，TearDown 显式清空
     * 由测试夹具经 KvuMockResetForTest 完成（每用例“干净盘”由夹具负责）。 */
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    if (hdl->dev != nullptr) {
        auto *dev = static_cast<MockDevice *>(hdl->dev);
        if (dev->openRefs > 0) {
            dev->openRefs--;
        }
    }
    hdl->dev = nullptr;
    hdl->ks = nullptr;
}

void KvuMockClearFaultsForTest()
{
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    gMockFailOpen.clear();
    gMockFailIterCreate.clear();
    gMockFailIterNext.clear();
    gMockFailMeta.clear();
    gMockMaxKeyLen.clear();
}

void KvuMockResetForTest()
{
    KvuMockClearFaultsForTest();
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    for (auto &item : gMockDevs) {
        std::lock_guard<std::mutex> storeGuard(item.second->store.lock);
        item.second->store.kv.clear();
    }
}

void KvuMockFailOpenForTest(const char *device)
{
    if (device == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    gMockFailOpen.insert(std::string(device));
}

void KvuMockFailIterCreateForTest(const char *device)
{
    if (device == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    gMockFailIterCreate.insert(std::string(device));
}

void KvuMockFailIterNextForTest(const char *device, uint32_t afterRecords)
{
    if (device == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    gMockFailIterNext[std::string(device)] = afterRecords;
}

void KvuMockFailMetaForTest(const char *device)
{
    if (device == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    gMockFailMeta.insert(std::string(device));
}

void KvuMockSetMaxKeyLenForTest(const char *device, uint32_t maxKeyLen)
{
    if (device == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    gMockMaxKeyLen[std::string(device)] = maxKeyLen;
}

uint32_t KvuMockRawCountForTest()
{
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    uint32_t total = 0;
    for (const auto &item : gMockDevs) {
        std::lock_guard<std::mutex> storeGuard(item.second->store.lock);
        total += static_cast<uint32_t>(item.second->store.kv.size());
    }
    return total;
}

uint32_t KvuMockDevKeyCountForTest(const char *device)
{
    if (device == nullptr) {
        return 0;
    }
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    MockDevice *dev = FindMockDev(device);
    if (dev == nullptr) {
        return 0;
    }
    std::lock_guard<std::mutex> storeGuard(dev->store.lock);
    return static_cast<uint32_t>(dev->store.kv.size());
}

uint32_t KvuMockDevOpenRefsForTest(const char *device)
{
    if (device == nullptr) {
        return 0;
    }
    std::lock_guard<std::mutex> guard(gMockDevMutex);
    MockDevice *dev = FindMockDev(device);
    return dev != nullptr ? dev->openRefs : 0;
}

uint64_t KvuMockOpenTotalForTest()
{
    return gMockOpenTotal.load();
}

uint32_t KvuMockLiveIteratorsForTest()
{
    return gMockLiveIters.load();
}
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // DEBUG_UT
