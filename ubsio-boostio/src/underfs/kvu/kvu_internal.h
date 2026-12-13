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

#ifndef BOOSTIO_KVU_INTERNAL_H
#define BOOSTIO_KVU_INTERNAL_H

/*
 * kvu 内部共享结构：
 * - kvu_ctx：对外不透明句柄的实际定义（多设备：设备句柄数组，下标即设备编号）；
 * - KvuDevOps：设备访问抽象（设备级 KV 的哑接口：整对象字节串读写 + 对象元数据查询）。
 *   真实实现位于 kvu_driver.cpp（#ifndef DEBUG_UT，dlopen libkvapi_sim），
 *   UT 仿真位于 test/llt/unit-tests/underfs/kvu_mock.cpp（#ifdef DEBUG_UT，std::map 实现，
 *   UT 载体，随 UT 用例同目录，夹具辅助声明见同目录 kvu_mock.h）。
 *   kvu_store.cpp（薄透传编排）编译期选择设备实现，保证两种形态跑同一份编排逻辑。
 */

#include <atomic>
#include <mutex>

#include "kvu_api.h"
#include "kvu_fmt.h"

namespace ock {
namespace bio {
namespace kvu {
/* 设备访问抽象：key/value 均为设备级字节串，实现方须满足 SNIA 语义
 * （key 4~255B、value<=max_value_len、retrieve offset 512 对齐、store=upsert、
 * delete 缺键返回 BIO_NOT_EXISTS，行为保真要求） */
struct KvuDevOps {
    /* 整对象写（upsert）。val 可为 nullptr（仅探在）时 valLen 必为 0。 */
    int (*store)(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, const uint8_t *val,
                 uint32_t valLen);
    /* 整对象读：从设备值偏移 off（512 对齐）读 bufCap 字节，outLen 返回实际长度。
     * 请求区间越界部分按设备语义截断（clamp）。缺键返回 BIO_NOT_EXISTS。 */
    int (*retrieve)(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, uint8_t *buf,
                    uint32_t bufCap, uint32_t *outLen, uint64_t off);
    /* 整对象删（delete_error 语义：缺键返回 BIO_NOT_EXISTS） */
    int (*del)(void *dev, void *ks, const uint8_t *key, uint32_t keyLen);
    /* 全量迭代：iterNext 每次向 keyBuf 写一条 [uint32 klen][key bytes]，keyLen 返回
     * 缓冲内字节数；枚举结束返回 BIO_NOT_EXISTS，其余错误返回 BIO_UFS_IOERR。 */
    int (*iterCreate)(void *dev, void *ks, void **iter);
    int (*iterNext)(void *dev, void *iter, uint8_t *keyBuf, uint32_t keyBufCap, uint32_t *keyLen);
    int (*iterDestroy)(void *dev, void *iter);
    /* 对象元数据查询（第 17 符号 kvsim_get_kvp_meta）：size/mtime 出参。
     * 缺键返回 BIO_NOT_EXISTS；载体无该符号时返回 BIO_UFS_IOERR。 */
    int (*getMeta)(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, uint64_t *size,
                   uint64_t *mtime);
    /* 设备缓冲分配（4096 对齐 bounce buffer） */
    void *(*malloc)(size_t size);
    void (*free)(void *ptr);
};

/* 单块设备的负载计数（kvu_store.cpp 原子累加，kvu_stop 时逐台打印）。
 * 仅为运行观测数据：不涉及任何 key 的元数据或数据，不参与设备选择。
 * storeOps、storeBytes、retrieveOps、retrieveBytes 只累计成功的数据面操作
 * （retrieveBytes 为设备实际返回的字节数）；failOps 为设备错误次数，
 * 缺键（BIO_NOT_EXISTS）属正常结果不计入。 */
struct KvuDevStat {
    std::atomic<uint64_t> storeOps{0};      /* 成功写次数 */
    std::atomic<uint64_t> storeBytes{0};    /* 成功写字节数 */
    std::atomic<uint64_t> retrieveOps{0};   /* 成功读次数 */
    std::atomic<uint64_t> retrieveBytes{0}; /* 成功读字节数（设备实际返回） */
    std::atomic<uint64_t> failOps{0};       /* 设备错误次数 */
};

/* 设备句柄（由 KvuDevOpen* 填充；含原子计数，不可拷贝） */
struct KvuDevHdl {
    void *dev{nullptr};
    void *ks{nullptr};
    const KvuDevOps *ops{nullptr};
    uint32_t maxValLen{0};  /* kvs_get_max_value_length 查询值 */
    uint32_t maxKeyLen{0};  /* 设备 key 上限（SNIA 255） */
    KvuDevStat stat;        /* 该设备的负载计数 */
};

/* 真实设备层（kvu_driver.cpp，#ifndef DEBUG_UT）。
 * device 为单个设备 URI（多设备时 kvu_init 按设备列表逐块调用）。 */
BResult KvuDevOpenReal(const kvu_params_t *p, const char *device, KvuDevHdl *hdl);
void KvuDevCloseReal(KvuDevHdl *hdl);

#ifdef DEBUG_UT
/* UT 内存设备接缝（kvu_store.cpp DEBUG_UT 分支调用；实现在测试树
 * test/llt/unit-tests/underfs/kvu_mock.cpp，夹具辅助声明见同目录 kvu_mock.h）。
 * device 为单个设备 URI（多设备时按设备名区分各自的独立存储）。 */
BResult KvuDevOpenMock(const kvu_params_t *p, const char *device, KvuDevHdl *hdl);
void KvuDevCloseMock(KvuDevHdl *hdl);
#endif

} // namespace kvu
} // namespace bio
} // namespace ock

/* kvu_ctx 实际定义：全局命名空间（匹配 kvu_api.h 的 C 前置声明 struct kvu_ctx）。
 * 多设备：devs 为按配置书写顺序排列的设备句柄数组（new[]，下标即设备编号），
 * devCount 为已打开、需要关闭的设备数：设备打开失败时不含该设备，
 * 能力校验失败时已含该设备（kvu_stop 据此逆序关闭）。
 * 数据面按 key 哈希对 devCount 取模选定下标，kvu 层不保存任何 key 的放置记录。 */
struct kvu_ctx {
    ock::bio::kvu::KvuDevHdl *devs{nullptr};
    uint32_t devCount{0};
    uint32_t userMaxKeyLen{ock::bio::kvu::KVU_USER_KEY_MAX};
    /* 迭代器串行复用保护（设备侧句柄上限 16，kvu 同时只持 1 个；多设备逐台枚举） */
    std::mutex lock;
};

#endif // BOOSTIO_KVU_INTERNAL_H
