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
/* KV 直连通道接口，绕过 FileSystem 的文件语义；仅 KvuSystem 实现，经 UnderFs::KvDirect() 获取。 */
class UfsKvDirect {
public:
    virtual ~UfsKvDirect() = default;

    /* 整对象覆盖写 */
    virtual BResult KvPut(const char *key, const char *value, const size_t len) = 0;

    /* 自 off 起读 len 字节至 value */
    virtual BResult KvGet(const char *key, char *value, const size_t len, const uint64_t off) = 0;

    /* 删除对象；不存在返回 BIO_NOT_EXISTS */
    virtual BResult KvDelete(const char *key) = 0;

    /* 元数据：对象总长与写入时刻 */
    virtual BResult KvStat(const char *key, uint64_t *size, uint64_t *mtime) = 0;

    /* 枚举：前缀匹配的对象逐个回调，返回非 0 终止 */
    virtual BResult KvList(const char *prefix, UfsKvListCb cb, void *user) = 0;
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_UFS_KV_DIRECT_H
