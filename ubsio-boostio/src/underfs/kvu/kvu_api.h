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

#ifndef BOOSTIO_KVU_API_H
#define BOOSTIO_KVU_API_H

/* kvu 对外接口：对象的元数据与数据由设备侧承载，本层只做参数校验、设备键映射、512 对齐读与选设备。
 * 返回值为 BResult：BIO_OK / BIO_NOT_EXISTS / BIO_UFS_IOERR / BIO_INVALID_PARAM / BIO_ALLOC_FAIL。 */

#include <stdint.h>

#include "bio_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* 设备 URI；多设备用逗号分隔（如 "/dev/kvsim0,/dev/kvsim1"），书写顺序即设备编号 */
    const char *device;
    const char *libPath;   /* libkvapi_sim.so 路径，NULL 表示按默认路径搜索 */
    const char *keyspace;  /* 默认 "ubsio"，独占使用（每块设备上同名 keyspace） */
} kvu_params_t;

typedef struct kvu_ctx kvu_ctx_t; /* 不透明句柄，定义见 kvu_internal.h */

/* 回调：每匹配到一个对象调用一次；返回非 0 终止枚举 */
typedef int (*kvu_list_cb)(void *user, const char *key, uint64_t size, uint64_t mtime);

#ifdef __cplusplus
}
#endif

/* C 链接；定义位于命名空间 ock::bio::kvu */
namespace ock {
namespace bio {
namespace kvu {
#ifdef __cplusplus
extern "C" {
#endif

/* 初始化：加载设备库并打开全部设备；任一设备失败则关闭已打开的设备。
 * 设备列表含空项、空白字符或重复设备名返回 BIO_INVALID_PARAM */
int kvu_init(const kvu_params_t *p, kvu_ctx_t **ctx);

/* 读：自 off 起读 len 字节至 buf；越界部分截断，off 越界返回 BIO_OK */
int kvu_get(kvu_ctx_t *ctx, const char *key, void *buf, uint32_t len, uint64_t off);

/* 写：整对象覆盖写；mtime 入参忽略，写入时刻由设备侧记录 */
int kvu_put(kvu_ctx_t *ctx, const char *key, const void *val, uint32_t len, uint64_t mtime);

/* 删：不存在返回 BIO_NOT_EXISTS */
int kvu_delete(kvu_ctx_t *ctx, const char *key);

/* 元数据：返回对象总长与写入时刻；不存在返回 BIO_NOT_EXISTS */
int kvu_stat(kvu_ctx_t *ctx, const char *key, uint64_t *size, uint64_t *mtime);

/* 枚举：按设备编号依次回调前缀匹配的对象；回调返回非 0 即终止并返回 BIO_OK，
 * 设备出错返回 BIO_UFS_IOERR */
int kvu_list(kvu_ctx_t *ctx, const char *prefix, kvu_list_cb cb, void *user);

/* 释放上下文并关闭全部设备 */
void kvu_stop(kvu_ctx_t *ctx);

#ifdef __cplusplus
}
#endif
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // BOOSTIO_KVU_API_H
