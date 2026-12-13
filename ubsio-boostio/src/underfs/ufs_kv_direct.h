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

#ifndef BOOSTIO_UFS_KV_DIRECT_H
#define BOOSTIO_UFS_KV_DIRECT_H

#include <stdint.h>
#include "bio_err.h"
#include "underfs_c.h"

namespace ock {
namespace bio {
/* KV 直连通道抽象接口（KV 语义模式，设计文档第 3.1 节）：
 * 原生 KV 契约——整对象原子 upsert、mtime 显式、回调流式 List，绕过 FileSystem
 * 文件语义接口。仅 KvuSystem 实现；ceph/hdfs/local 天然不实现，
 * UnderFs::KvDirect() 经 dynamic_cast 探测能力。签名与 underfs_c.h 的 UfsKv*
 * C ABI 对齐（回调类型为 UfsKvListCb）。 */
class UfsKvDirect {
public:
    virtual ~UfsKvDirect() = default;

    /* 写：整对象覆盖写（单 KV upsert），mtime 由虚拟对象存储侧记录 */
    virtual BResult KvPut(const char *key, const char *value, const size_t len) = 0;

    /* 读：从 payload 偏移 off 读取 len 字节至 value */
    virtual BResult KvGet(const char *key, char *value, const size_t len, const uint64_t off) = 0;

    /* 删：在 key 哈希选中的设备上删除；不存在返回 BIO_NOT_EXISTS */
    virtual BResult KvDelete(const char *key) = 0;

    /* 元数据：对象总长与写入时刻（原生 KV 契约，无文件语义过滤） */
    virtual BResult KvStat(const char *key, uint64_t *size, uint64_t *mtime) = 0;

    /* 枚举：前缀匹配逐个回调，流式无封顶，回调返回非 0 提前终止 */
    virtual BResult KvList(const char *prefix, UfsKvListCb cb, void *user) = 0;
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_UFS_KV_DIRECT_H
