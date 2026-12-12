/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.

 * ubs-io is licensed under the Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *      http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A
 * PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

/*
 * libkvapi_sim：虚拟对象存储（唯一交付载体）。
 * 供 kvu dlopen 加载——导出 16 个 SNIA 符号 + 第 17 个 sim 私有符号
 * kvsim_get_kvp_meta（对象元数据通道），产品代码零改动接入。
 * 对象语义（元数据 / 大值直存 / 覆盖原子性）由本库承载，kvu 层为薄透传——
 * 本库不是任何真实 SNIA 设备的仿真（SNIA 真机不在接入范围）。
 *
 * 存储引擎：仅进程私有实例——匿名内存映射，纯内存、单进程、退出即丢
 * （无持久化、无跨进程共享，进程重启数据清零）。
 *
 * 安全红线（仓库 AGENTS.md）：只操作进程内存（匿名 mmap），不打开/
 * 创建/映射任何文件，禁止触碰任何真实 /dev/* 设备；device URI 仅作为注册键使用
 * （不 open/stat 任何路径，长度受限）。
 *
 * 已知与蓝本（OpenMPDK）的实现差异：
 *   - keyspace 为句柄注册，不做键空间数据隔离（kvu 独占单 keyspace）；
 *   - kvs_iterate_next 每次返回 1 条，枚举结束返回 KVS_ERR_KEY_NOT_EXIST（自洽 ABI）。
 */

#include "kv_snia.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <sys/mman.h>
#include <vector>

namespace {

/* ---------------- 环境参数（故障注入表，均带默认关闭值） ---------------- */

constexpr uint64_t KVSIM_DEFAULT_MAX_VALUE_LEN = 67108864; /* 64 MiB：UBSIO 单对象上限
                                                              （16 × 4 MiB slice 组装）；
                                                              虚拟对象存储不按 4 MiB 截断 */
constexpr uint64_t KVSIM_ARENA_SIZE = 10ULL << 30;       /* 10 GiB：槽数组 + 值区（虚拟内存 lazy 分配） */
constexpr uint32_t KVSIM_NSLOT = 1u << 20;               /* 1M 槽 */
constexpr uint32_t KVSIM_MAX_ITERATORS = 16;              /* 设备侧迭代器句柄上限 */
constexpr uint32_t KVSIM_SNIA_ALIGN = 512;

struct SimEnv {
    uint64_t maxValueLen = KVSIM_DEFAULT_MAX_VALUE_LEN;
    uint64_t faultIoAfter = 0;        /* KVSIM_FAULT_IO：第 N 次 IO 返回 KVS_ERR_SYS_IO */
    bool faultCapacity = false;       /* KVSIM_FAULT_CAPACITY */
    bool rejectZeroMask = false;      /* KVSIM_REJECT_ZERO_MASK */
    int iterFormat = 0;               /* KVSIM_ITER_FORMAT：0=TLV 蓝本格式，1=flat 模拟真机差异 */

    static SimEnv Load()
    {
        SimEnv e;
        const char *v = nullptr;
        v = getenv("KVSIM_MAX_VALUE_LEN");
        if (v != nullptr && v[0] != '\0') {
            uint64_t n = strtoull(v, nullptr, 10);
            if (n >= 1024 && n <= UINT32_MAX) {
                e.maxValueLen = n;
            }
        }
        v = getenv("KVSIM_FAULT_IO");
        if (v != nullptr && v[0] != '\0') {
            e.faultIoAfter = strtoull(v, nullptr, 10);
        }
        v = getenv("KVSIM_FAULT_CAPACITY");
        if (v != nullptr && v[0] != '\0') {
            e.faultCapacity = (strcmp(v, "1") == 0);
        }
        v = getenv("KVSIM_REJECT_ZERO_MASK");
        if (v != nullptr && v[0] != '\0') {
            e.rejectZeroMask = (strcmp(v, "1") == 0);
        }
        v = getenv("KVSIM_ITER_FORMAT");
        if (v != nullptr && v[0] != '\0') {
            e.iterFormat = atoi(v);
        }
        return e;
    }
};

/* ---------------- mmap 单引擎 ---------------- */

constexpr uint32_t KVSIM_SLOT_EMPTY = 0;
constexpr uint32_t KVSIM_SLOT_ACTIVE = 1;
constexpr uint32_t KVSIM_SLOT_DELETED = 2;
constexpr uint64_t KVSIM_MAGIC = 0x4B53494DULL; /* 'KSIM' */
constexpr uint32_t KVSIM_LAYOUT_VERSION = 1;

struct SimHeader {
    uint64_t magic;
    uint32_t version;
    uint32_t nslot;
    uint64_t valBase;    /* 值区起点（槽数组之后） */
    uint64_t valNext;    /* 值区分配指针（单调递增） */
    uint64_t valCap;     /* 值区容量 */
};

struct SimSlot {
    std::atomic<uint32_t> state; /* 单字原子翻转：EMPTY→ACTIVE（提交）、ACTIVE→DELETED */
    uint32_t klen;
    uint32_t vlen;
    uint64_t voff;
    uint64_t mtime; /* 写入时刻（秒，对象元数据，store 时记录） */
    uint8_t key[KVS_KEY_MAX_LEN];
};

/* 引擎：一个匿名 mmap 区域（进程私有，纯内存），槽数组 + 值区。
 * 写路径互斥（进程内 mutex）；读路径无锁（acquire 读状态）。 */
struct SimEngine {
    void *base = nullptr; /* mmap 基址（含 SimHeader） */
    size_t mapSize = 0;
    SimHeader *hdr = nullptr;
    SimSlot *slots = nullptr;
    uint8_t *valArea = nullptr;
    std::mutex writeLock; /* 进程内写互斥 */

    SimSlot *SlotAt(uint32_t i)
    {
        return &slots[i];
    }

    static uint32_t Hash(const uint8_t *key, uint32_t len)
    {
        uint32_t h = 2166136261u; /* FNV-1a */
        for (uint32_t i = 0; i < len; i++) {
            h ^= key[i];
            h *= 16777619u;
        }
        return h;
    }

    /* 值区追加分配（写锁内调用） */
    uint64_t AllocVal(uint32_t len)
    {
        uint64_t cur = hdr->valNext;
        if (cur + len > hdr->valCap) {
            return UINT64_MAX; /* 容量耗尽 → KVS_ERR_KS_CAPACITY */
        }
        hdr->valNext = cur + len;
        return cur;
    }

    /* 查找：返回匹配 key 的 ACTIVE 槽；同 key 多代 ACTIVE 时取 voff 最大者（新值） */
    SimSlot *Find(const uint8_t *key, uint32_t klen)
    {
        uint32_t start = Hash(key, klen) % hdr->nslot;
        SimSlot *best = nullptr;
        for (uint32_t probe = 0; probe < hdr->nslot; probe++) {
            SimSlot *s = SlotAt((start + probe) % hdr->nslot);
            uint32_t st = s->state.load(std::memory_order_acquire);
            if (st == KVSIM_SLOT_EMPTY) {
                break; /* 探测终止（无删除回收场景下 EMPTY 即终点） */
            }
            if (st == KVSIM_SLOT_ACTIVE && s->klen == klen && memcmp(s->key, key, klen) == 0) {
                if (best == nullptr || s->voff > best->voff) {
                    best = s;
                }
            }
        }
        return best;
    }

    /* 写（upsert）：新槽追加式提交——先写槽字段与值数据，后原子翻转 state（无锁读者的
     * 发布次序：先值区后索引原子翻转）；旧 ACTIVE 槽置 DELETED */
    kvs_result_t Put(const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen,
                     uint64_t mtime)
    {
        std::lock_guard<std::mutex> guard(writeLock);
        return PutLocked(key, klen, val, vlen, mtime);
    }

    kvs_result_t PutLocked(const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen,
                           uint64_t mtime)
    {
        uint64_t voff = AllocVal(vlen);
        if (voff == UINT64_MAX) {
            return KVS_ERR_KS_CAPACITY;
        }
        memcpy(valArea + voff, val, vlen); /* 1. 先写值数据区 */

        uint32_t start = Hash(key, klen) % hdr->nslot;
        SimSlot *slot = nullptr;
        for (uint32_t probe = 0; probe < hdr->nslot; probe++) {
            SimSlot *s = SlotAt((start + probe) % hdr->nslot);
            uint32_t st = s->state.load(std::memory_order_acquire);
            if (st == KVSIM_SLOT_EMPTY) {
                slot = s;
                break; /* 哈希同起点：本 key 全部记录都在首个 EMPTY 之前 */
            }
        }
        if (slot == nullptr) {
            hdr->valNext -= vlen; /* 回退值区分配（写锁内安全） */
            return KVS_ERR_KS_CAPACITY; /* 探测满：槽耗尽 */
        }
        slot->klen = klen; /* 2. 写槽字段（翻转前完成） */
        slot->vlen = vlen;
        slot->voff = voff;
        slot->mtime = mtime;
        memcpy(slot->key, key, klen);
        slot->state.store(KVSIM_SLOT_ACTIVE, std::memory_order_release); /* 3. 原子提交 */
        /* 4. 旧代（全部）失效：维持“每 key 至多一个 ACTIVE”不变量；只删一个会让
         * Del 后“幽灵复活”（历史缺陷教训），故防御式逐一置 DELETED */
        for (uint32_t probe = 0; probe < hdr->nslot; probe++) {
            SimSlot *s = SlotAt((start + probe) % hdr->nslot);
            uint32_t st = s->state.load(std::memory_order_acquire);
            if (st == KVSIM_SLOT_EMPTY) {
                break;
            }
            if (st == KVSIM_SLOT_ACTIVE && s != slot && s->klen == klen &&
                memcmp(s->key, key, klen) == 0) {
                s->state.store(KVSIM_SLOT_DELETED, std::memory_order_release);
            }
        }
        return KVS_SUCCESS;
    }

    kvs_result_t Get(const uint8_t *key, uint32_t klen, uint8_t *buf, uint32_t bufCap,
                     uint32_t *outLen, uint32_t offset)
    {
        SimSlot *s = Find(key, klen);
        if (s == nullptr) {
            return KVS_ERR_KEY_NOT_EXIST;
        }
        if (offset >= s->vlen) {
            *outLen = 0; /* 请求区间在对象外：截断为 0（设备语义） */
            return KVS_SUCCESS;
        }
        uint32_t avail = s->vlen - offset;
        uint32_t n = bufCap < avail ? bufCap : avail;
        memcpy(buf, valArea + s->voff + offset, n);
        *outLen = n;
        return KVS_SUCCESS;
    }

    kvs_result_t Del(const uint8_t *key, uint32_t klen)
    {
        std::lock_guard<std::mutex> guard(writeLock);
        /* 失效全部同 key 活跃槽（保持单 ACTIVE 不变量，见 PutLocked 步骤 4 注释） */
        uint32_t start = Hash(key, klen) % hdr->nslot;
        uint32_t deleted = 0;
        for (uint32_t probe = 0; probe < hdr->nslot; probe++) {
            SimSlot *s = SlotAt((start + probe) % hdr->nslot);
            uint32_t st = s->state.load(std::memory_order_acquire);
            if (st == KVSIM_SLOT_EMPTY) {
                break;
            }
            if (st == KVSIM_SLOT_ACTIVE && s->klen == klen && memcmp(s->key, key, klen) == 0) {
                s->state.store(KVSIM_SLOT_DELETED, std::memory_order_release);
                deleted++;
            }
        }
        return deleted > 0 ? KVS_SUCCESS : KVS_ERR_KEY_NOT_EXIST;
    }

    /* 全量键快照（字节序有序，确定性输出利于同例多层复跑比对） */
    std::vector<std::string> Keys()
    {
        std::vector<std::string> out;
        for (uint32_t i = 0; i < hdr->nslot; i++) {
            SimSlot *s = SlotAt(i);
            if (s->state.load(std::memory_order_acquire) == KVSIM_SLOT_ACTIVE) {
                out.emplace_back(reinterpret_cast<const char *>(s->key), s->klen);
            }
        }
        return out; /* 槽数组顺序即稳定（不做 sort，输出确定性，利于多层复跑比对） */
    }

    void Close()
    {
        if (base != nullptr) {
            munmap(base, mapSize);
            base = nullptr;
        }
    }
};

/* 引擎初始化：进程私有匿名内存映射（纯内存，无文件后备，进程退出即丢） */
kvs_result_t EngineOpen(SimEngine *eng)
{
    size_t slotAreaSize = sizeof(SimSlot) * KVSIM_NSLOT;
    eng->mapSize = sizeof(SimHeader) + slotAreaSize;
    eng->mapSize = (eng->mapSize + 0xFFF) & ~0xFFFULL; /* 页对齐 */
    uint64_t valBase = eng->mapSize;
    uint64_t total = KVSIM_ARENA_SIZE;
    if (total <= valBase) {
        return KVS_ERR_SYS_IO;
    }

    eng->base = mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (eng->base == MAP_FAILED) {
        eng->base = nullptr;
        return KVS_ERR_SYS_IO;
    }
    eng->hdr = static_cast<SimHeader *>(eng->base);
    memset(eng->base, 0, eng->mapSize);
    eng->hdr->magic = KVSIM_MAGIC;
    eng->hdr->version = KVSIM_LAYOUT_VERSION;
    eng->hdr->nslot = KVSIM_NSLOT;
    eng->hdr->valBase = valBase;
    eng->hdr->valNext = 0;
    eng->hdr->valCap = total - valBase;
    eng->slots = reinterpret_cast<SimSlot *>(static_cast<uint8_t *>(eng->base) + sizeof(SimHeader));
    eng->valArea = static_cast<uint8_t *>(eng->base) + eng->hdr->valBase;
    eng->mapSize = total;
    return KVS_SUCCESS;
}

/* ---------------- 设备 / keyspace / 迭代器注册表 ---------------- */

struct SimIterator {
    std::vector<std::string> keys;
    size_t pos = 0;
    int iterFormat = 0;
};

struct SimDevice {
    SimEngine engine;
    SimEnv env;
    uint32_t maxValueLen = KVSIM_DEFAULT_MAX_VALUE_LEN;
    std::mutex lock;
    std::map<std::string, bool> keyspaces; /* name -> 存在（kvu 独占单 keyspace，不隔离数据） */
    std::map<uint64_t, SimIterator *> iterators;
    uint64_t nextIterId = 1;
    std::atomic<uint64_t> opCount{0}; /* 故障注入的操作计数 */
};

std::mutex gDevMutex;
std::map<std::string, SimDevice *> gDevices; /* device URI → 设备（_device_opened 去重语义） */
std::atomic<uint64_t> gAllocCount{0};        /* _kvs_malloc/_kvs_free 泄漏检测计数 */

/* 故障注入：每次 store/retrieve/delete 前调用；返回非 KVS_SUCCESS 时直接失败 */
kvs_result_t FaultGate(SimDevice *dev, bool isWrite)
{
    uint64_t n = dev->opCount.fetch_add(1) + 1;
    if (dev->env.faultIoAfter != 0 && n == dev->env.faultIoAfter) {
        return KVS_ERR_SYS_IO; /* 第 N 次 IO 注入 */
    }
    if (isWrite && dev->env.faultCapacity) {
        return KVS_ERR_KS_CAPACITY; /* 持续容量错误（故障注入） */
    }
    return KVS_SUCCESS;
}

SimDevice *DevOf(kvs_device_handle_t dev)
{
    return reinterpret_cast<SimDevice *>(dev);
}

} // namespace

/* ---------------- 符号导出：16 SNIA + 第 17 sim 私有（与 kvu_snia.h 原型一致） ---------------- */

extern "C" {

kvs_result_t kvs_open_device(const char *device_name, kvs_device_handle_t *dev)
{
    if (device_name == nullptr || dev == nullptr || device_name[0] == '\0') {
        return KVS_ERR_DEV_NOT_EXIST;
    }
    /* 安全红线：device URI 仅作为注册键，不 open/stat 任何 /dev/* 路径 */
    std::string uri = device_name;
    if (uri.size() >= 4096) {
        return KVS_ERR_DEV_NOT_EXIST;
    }
    std::lock_guard<std::mutex> guard(gDevMutex);
    if (gDevices.find(uri) != gDevices.end()) {
        return KVS_ERR_DEV_OPENED; /* _device_opened 去重语义（蓝本行为） */
    }
    SimEnv env = SimEnv::Load();
    auto *d = new (std::nothrow) SimDevice();
    if (d == nullptr) {
        return KVS_ERR_MALLOC_FAIL;
    }
    d->env = env;
    d->maxValueLen = static_cast<uint32_t>(env.maxValueLen);
    kvs_result_t r = EngineOpen(&d->engine);
    if (r != KVS_SUCCESS) {
        delete d;
        return r;
    }
    gDevices[uri] = d;
    *dev = reinterpret_cast<kvs_device_handle_t>(d);
    return KVS_SUCCESS;
}

kvs_result_t kvs_close_device(kvs_device_handle_t dev)
{
    if (dev == nullptr) {
        return KVS_ERR_DEV_NOT_EXIST;
    }
    SimDevice *d = DevOf(dev);
    {
        std::lock_guard<std::mutex> guard(d->lock);
        for (auto &kv : d->iterators) {
            delete kv.second;
        }
        d->iterators.clear();
        d->keyspaces.clear();
        d->engine.Close(); /* munmap 释放 10 GiB 虚拟内存区域（匿名映射，无文件） */
    }
    {
        std::lock_guard<std::mutex> guard(gDevMutex);
        for (auto it = gDevices.begin(); it != gDevices.end(); ++it) {
            if (it->second == d) {
                gDevices.erase(it);
                break;
            }
        }
    }
    delete d;
    return KVS_SUCCESS;
}

kvs_result_t kvs_get_device_info(kvs_device_handle_t dev, kvs_device_info_t *info)
{
    if (dev == nullptr || info == nullptr) {
        return KVS_ERR_DEV_NOT_EXIST;
    }
    SimDevice *d = DevOf(dev);
    info->maxKeyLen = KVS_KEY_MAX_LEN;
    info->maxValueLen = d->maxValueLen;
    return KVS_SUCCESS;
}

kvs_result_t kvs_get_max_value_length(kvs_device_handle_t dev, uint32_t *max_value_len)
{
    if (dev == nullptr || max_value_len == nullptr) {
        return KVS_ERR_DEV_NOT_EXIST;
    }
    *max_value_len = DevOf(dev)->maxValueLen;
    return KVS_SUCCESS;
}

kvs_result_t kvs_create_key_space(kvs_device_handle_t dev, const char *name, uint16_t name_len,
                                  void *private1, void *private2)
{
    (void)private1;
    (void)private2;
    if (dev == nullptr || name == nullptr || name_len == 0) {
        return KVS_ERR_KS_NOT_EXIST;
    }
    SimDevice *d = DevOf(dev);
    std::lock_guard<std::mutex> guard(d->lock);
    std::string ks(name, name_len);
    if (d->keyspaces.count(ks) != 0) {
        return KVS_ERR_KS_EXIST; /* 容忍语义：kvu_init 收敛为 BIO_OK */
    }
    d->keyspaces[ks] = true;
    return KVS_SUCCESS;
}

kvs_result_t kvs_open_key_space(kvs_device_handle_t dev, const char *name, uint16_t name_len,
                                kvs_key_space_handle_t *ks, void *private1, void *private2)
{
    (void)private1;
    (void)private2;
    if (dev == nullptr || name == nullptr || ks == nullptr || name_len == 0) {
        return KVS_ERR_KS_NOT_EXIST;
    }
    SimDevice *d = DevOf(dev);
    std::lock_guard<std::mutex> guard(d->lock);
    std::string key(name, name_len);
    if (d->keyspaces.count(key) == 0) {
        return KVS_ERR_KS_NOT_EXIST;
    }
    *ks = reinterpret_cast<kvs_key_space_handle_t>(d); /* 单 keyspace：句柄与设备同源 */
    return KVS_SUCCESS;
}

kvs_result_t kvs_close_key_space(kvs_device_handle_t dev, kvs_key_space_handle_t ks,
                                 void *private1, void *private2)
{
    (void)dev;
    (void)ks;
    (void)private1;
    (void)private2;
    return KVS_SUCCESS; /* keyspace 注册数据随 close_device 释放 */
}

kvs_result_t kvs_store_kvp(kvs_device_handle_t dev, kvs_key_space_handle_t ks, const kvs_key_t *key,
                           const kvs_value_t *value, const kvs_option_store_t *option,
                           void *private1, void *private2)
{
    (void)ks;
    (void)private1;
    (void)private2;
    if (dev == nullptr || key == nullptr || key->key == nullptr || value == nullptr ||
        value->value == nullptr) {
        return KVS_ERR_KEY_LEN_INVALID;
    }
    SimDevice *d = DevOf(dev);
    /* 行为保真：key 4~255 强校验，逼 kvu 的 '\0' 右填充路径真实生效 */
    if (key->length < 4 || key->length > KVS_KEY_MAX_LEN) {
        return KVS_ERR_KEY_LEN_INVALID;
    }
    if (value->length > d->maxValueLen) {
        return KVS_ERR_VALUE_LEN_INVALID;
    }
    /* 仅依赖默认选项（KVS_STORE_POST） */
    if (option != nullptr && option->stg != KVS_STORE_POST) {
        return KVS_ERR_OPTION_INVALID;
    }
    if (value->offset != 0) {
        return KVS_ERR_VALUE_OFFSET_INVALID;
    }
    kvs_result_t r = FaultGate(d, true);
    if (r != KVS_SUCCESS) {
        return r;
    }
    /* 对象元数据：写入时刻由设备侧记录 */
    return d->engine.Put(key->key, key->length, value->value, value->length,
                         static_cast<uint64_t>(time(nullptr)));
}

kvs_result_t kvs_retrieve_kvp(kvs_device_handle_t dev, kvs_key_space_handle_t ks, const kvs_key_t *key,
                              kvs_value_t *value, const kvs_option_retrieve_t *option,
                              void *private1, void *private2)
{
    (void)ks;
    (void)option;
    (void)private1;
    (void)private2;
    if (dev == nullptr || key == nullptr || key->key == nullptr || value == nullptr ||
        value->value == nullptr) {
        return KVS_ERR_KEY_LEN_INVALID;
    }
    SimDevice *d = DevOf(dev);
    if (key->length < 4 || key->length > KVS_KEY_MAX_LEN) {
        return KVS_ERR_KEY_LEN_INVALID;
    }
    /* 行为保真：offset 512 对齐强校验，逼 kvu 的 align-down + bounce 路径 */
    if ((value->offset % KVSIM_SNIA_ALIGN) != 0) {
        return KVS_ERR_VALUE_OFFSET_INVALID;
    }
    kvs_result_t r = FaultGate(d, false);
    if (r != KVS_SUCCESS) {
        return r;
    }
    uint32_t outLen = 0;
    r = d->engine.Get(key->key, key->length, value->value, value->length, &outLen, value->offset);
    if (r == KVS_SUCCESS) {
        value->length = outLen;
    }
    return r;
}

kvs_result_t kvs_delete_kvp(kvs_device_handle_t dev, kvs_key_space_handle_t ks, const kvs_key_t *key,
                            const kvs_option_delete_t *option, void *private1, void *private2)
{
    (void)ks;
    (void)private1;
    (void)private2;
    if (dev == nullptr || key == nullptr || key->key == nullptr) {
        return KVS_ERR_KEY_LEN_INVALID;
    }
    SimDevice *d = DevOf(dev);
    if (key->length < 4 || key->length > KVS_KEY_MAX_LEN) {
        return KVS_ERR_KEY_LEN_INVALID;
    }
    kvs_result_t r = FaultGate(d, false);
    if (r != KVS_SUCCESS) {
        return r;
    }
    r = d->engine.Del(key->key, key->length);
    if (r == KVS_ERR_KEY_NOT_EXIST && (option == nullptr || option->kvs_delete_error == 0)) {
        return KVS_SUCCESS; /* 缺键默认成功（蓝本语义；kvu 用 kvs_delete_error=true） */
    }
    return r;
}

kvs_result_t kvs_create_iterator(kvs_device_handle_t dev, kvs_key_space_handle_t ks,
                                 const kvs_key_t *mask, const kvs_option_iter_create_t *option,
                                 kvs_iterator_handle_t *iter, void *private1, void *private2)
{
    (void)ks;
    (void)private1;
    (void)private2;
    if (dev == nullptr || iter == nullptr) {
        return KVS_ERR_DEV_NOT_EXIST;
    }
    SimDevice *d = DevOf(dev);
    /* 拒绝零掩码开关：验证 kvu 的 256 掩码轮扫退化路径 */
    if (mask == nullptr && d->env.rejectZeroMask) {
        return KVS_ERR_OPTION_INVALID;
    }
    if (mask != nullptr) {
        return KVS_ERR_OPTION_INVALID; /* 掩码枚举暂不实现（kvu 仅用全量 + 主机侧过滤） */
    }
    if (option != nullptr && option->keylen_fixed != 0) {
        return KVS_ERR_OPTION_INVALID; /* 仅支持 keylen_fixed=false（蓝本路径） */
    }
    std::lock_guard<std::mutex> guard(d->lock);
    if (d->iterators.size() >= KVSIM_MAX_ITERATORS) {
        return KVS_ERR_MAX_ITERATORS; /* 设备侧句柄上限 16 */
    }
    auto *it = new (std::nothrow) SimIterator();
    if (it == nullptr) {
        return KVS_ERR_MALLOC_FAIL;
    }
    it->keys = d->engine.Keys(); /* 快照 */
    it->iterFormat = d->env.iterFormat;
    uint64_t id = d->nextIterId++;
    d->iterators[id] = it;
    *iter = id;
    return KVS_SUCCESS;
}

kvs_result_t kvs_iterate_next(kvs_device_handle_t dev, kvs_iterator_handle_t iter, kvs_key_t *key,
                              kvs_value_t *value, const kvs_option_iter_next_t *option,
                              uint32_t *num_entries, void *private1, void *private2)
{
    (void)value;
    (void)option;
    (void)private1;
    (void)private2;
    if (dev == nullptr || key == nullptr || key->key == nullptr || num_entries == nullptr) {
        return KVS_ERR_DEV_NOT_EXIST;
    }
    SimDevice *d = DevOf(dev);
    std::lock_guard<std::mutex> guard(d->lock);
    auto it = d->iterators.find(iter);
    if (it == d->iterators.end()) {
        return KVS_ERR_ITERATOR_EXPIRED;
    }
    SimIterator *cursor = it->second;
    if (cursor->pos >= cursor->keys.size()) {
        *num_entries = 0;
        return KVS_ERR_KEY_NOT_EXIST; /* 枚举结束（自洽 ABI：driver 同约定） */
    }
    const std::string &k = cursor->keys[cursor->pos];
    cursor->pos++;
    if (cursor->iterFormat == 0) {
        /* 蓝本格式：[uint32 klen][key bytes]，klen 小端（自洽 ABI） */
        uint32_t need = sizeof(uint32_t) + static_cast<uint32_t>(k.size());
        if (need > key->length) {
            return KVS_ERR_VALUE_BUFFER_SMALL;
        }
        uint32_t klen = static_cast<uint32_t>(k.size());
        memcpy(key->key, &klen, sizeof(uint32_t));
        memcpy(key->key + sizeof(uint32_t), k.data(), k.size());
        key->length = static_cast<uint16_t>(need);
        *num_entries = need; /* 与 driver 的自洽约定：承载缓冲内字节数 */
    } else {
        /* KVSIM_ITER_FORMAT=1：flat 格式模拟真机差异（klen 经返回值承载） */
        if (k.size() > key->length) {
            return KVS_ERR_VALUE_BUFFER_SMALL;
        }
        memcpy(key->key, k.data(), k.size());
        key->length = static_cast<uint16_t>(k.size());
        *num_entries = static_cast<uint32_t>(k.size());
    }
    return KVS_SUCCESS;
}

kvs_result_t kvs_delete_iterator(kvs_device_handle_t dev, kvs_iterator_handle_t iter,
                                 void *private1, void *private2)
{
    (void)private1;
    (void)private2;
    if (dev == nullptr) {
        return KVS_ERR_DEV_NOT_EXIST;
    }
    SimDevice *d = DevOf(dev);
    std::lock_guard<std::mutex> guard(d->lock);
    auto it = d->iterators.find(iter);
    if (it == d->iterators.end()) {
        return KVS_ERR_ITERATOR_EXPIRED;
    }
    delete it->second;
    d->iterators.erase(it);
    return KVS_SUCCESS;
}

void *_kvs_malloc(size_t size, size_t alignment, const char *file)
{
    (void)file;
    if (size == 0) {
        return nullptr;
    }
    void *p = nullptr;
    size_t align = alignment < sizeof(void *) ? sizeof(void *) : alignment;
    if (posix_memalign(&p, align, size) != 0) {
        return nullptr;
    }
    gAllocCount.fetch_add(1);
    return p;
}

void *_kvs_zalloc(size_t size, size_t alignment, const char *file)
{
    void *p = _kvs_malloc(size, alignment, file);
    if (p != nullptr) {
        memset(p, 0, size);
    }
    return p;
}

void _kvs_free(void *ptr, const char *file)
{
    (void)file;
    if (ptr != nullptr) {
        gAllocCount.fetch_sub(1); /* 泄漏检测 */
        free(ptr);
    }
}

/* ---- 第 17 符号：sim 私有对象元数据通道（非 SNIA 标准） ---- */

kvs_result_t kvsim_get_kvp_meta(kvs_device_handle_t dev, kvs_key_space_handle_t ks,
                                const kvs_key_t *key, kvsim_kvp_meta_t *meta)
{
    (void)ks;
    if (dev == nullptr || key == nullptr || key->key == nullptr || meta == nullptr) {
        return KVS_ERR_KEY_LEN_INVALID;
    }
    SimDevice *d = DevOf(dev);
    if (key->length < 4 || key->length > KVS_KEY_MAX_LEN) {
        return KVS_ERR_KEY_LEN_INVALID;
    }
    SimSlot *s = d->engine.Find(key->key, key->length); /* 无锁读（与 retrieve 同路径） */
    if (s == nullptr) {
        return KVS_ERR_KEY_NOT_EXIST;
    }
    meta->value_len = s->vlen;
    meta->mtime = s->mtime;
    meta->rsv = 0;
    return KVS_SUCCESS;
}

} // extern "C"
