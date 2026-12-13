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

/* kvu 内部共享结构。设备访问抽象 KvuDevOps 有两种实现：
 * 产品构建为 kvu_driver.cpp，UT 构建（DEBUG_UT）为测试树 kvu_mock.cpp。 */

#include <atomic>
#include <mutex>

#include "kvu_api.h"
#include "kvu_fmt.h"

namespace ock {
namespace bio {
namespace kvu {
/* 设备访问抽象：整对象读写、删除、枚举与元数据查询，返回值为 BResult */
struct KvuDevOps {
    /* 整对象覆盖写 */
    int (*store)(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, const uint8_t *val,
                 uint32_t valLen);
    /* 整对象读：off 须 512 对齐，越界部分截断；outLen 返回实际长度，缺键返回 BIO_NOT_EXISTS */
    int (*retrieve)(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, uint8_t *buf,
                    uint32_t bufCap, uint32_t *outLen, uint64_t off);
    /* 整对象删；缺键返回 BIO_NOT_EXISTS */
    int (*del)(void *dev, void *ks, const uint8_t *key, uint32_t keyLen);
    /* 全量迭代：iterNext 每次写一条 [uint32 klen][key bytes]，keyLen 返回字节数；枚举结束返回 BIO_NOT_EXISTS。 */
    int (*iterCreate)(void *dev, void *ks, void **iter);
    int (*iterNext)(void *dev, void *iter, uint8_t *keyBuf, uint32_t keyBufCap, uint32_t *keyLen);
    int (*iterDestroy)(void *dev, void *iter);
    /* 对象元数据查询；缺键返回 BIO_NOT_EXISTS，设备库不支持时返回 BIO_UFS_IOERR */
    int (*getMeta)(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, uint64_t *size,
                   uint64_t *mtime);
    /* 设备缓冲分配（4096 对齐） */
    void *(*malloc)(size_t size);
    void (*free)(void *ptr);
};

/* 单块设备的负载计数（kvu_stop 时打印，不参与设备选择）：只累计成功的操作，缺键不计入 failOps。 */
struct KvuDevStat {
    std::atomic<uint64_t> storeOps{0};      /* 写次数 */
    std::atomic<uint64_t> storeBytes{0};    /* 写字节数 */
    std::atomic<uint64_t> retrieveOps{0};   /* 读次数 */
    std::atomic<uint64_t> retrieveBytes{0}; /* 读字节数（设备实际返回） */
    std::atomic<uint64_t> failOps{0};       /* 设备错误次数 */
};

/* 设备句柄（由 KvuDevOpen* 填充，不可拷贝） */
struct KvuDevHdl {
    void *dev{nullptr};
    void *ks{nullptr};
    const KvuDevOps *ops{nullptr};
    uint32_t maxValLen{0};  /* 设备单值长度上限 */
    uint32_t maxKeyLen{0};  /* 设备 key 长度上限 */
    KvuDevStat stat;        /* 负载计数 */
};

/* 真实设备层（kvu_driver.cpp）；device 为单个设备 URI */
BResult KvuDevOpenReal(const kvu_params_t *p, const char *device, KvuDevHdl *hdl);
void KvuDevCloseReal(KvuDevHdl *hdl);

#ifdef DEBUG_UT
/* UT 内存设备实现（kvu_mock.cpp）；不同设备名对应独立存储 */
BResult KvuDevOpenMock(const kvu_params_t *p, const char *device, KvuDevHdl *hdl);
void KvuDevCloseMock(KvuDevHdl *hdl);
#endif

} // namespace kvu
} // namespace bio
} // namespace ock

/* kvu_ctx 实际定义（全局命名空间）：devs 为设备句柄数组，下标即设备编号；
 * devCount 为已打开、需由 kvu_stop 关闭的设备数。 */
struct kvu_ctx {
    ock::bio::kvu::KvuDevHdl *devs{nullptr};
    uint32_t devCount{0};
    uint32_t userMaxKeyLen{ock::bio::kvu::KVU_USER_KEY_MAX};
    /* 保证 kvu_list 串行执行 */
    std::mutex lock;
};

#endif // BOOSTIO_KVU_INTERNAL_H
