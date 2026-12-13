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

/*
 * kvu 最小封装对外接口（6 个数据面方法 + 私有生命周期方法 kvu_stop）：
 * put/get/delete/stat/list 薄透传 + kvu_stat（对象元数据经第 17 符号 kvsim_get_kvp_meta）。
 * 返回值直接复用 BResult（BIO_OK / BIO_NOT_EXISTS / BIO_UFS_IOERR / BIO_INVALID_PARAM /
 * BIO_ALLOC_FAIL），KvuSystem 不做二次翻译。
 */

#include <stdint.h>

#include "bio_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* 设备 URI（注册键，唯一载体为 libkvapi_sim）。多设备：逗号分隔，如
     * "/dev/kvsim0,/dev/kvsim1"，书写顺序即设备编号；只写一个值即单设备。
     * 数据面按 key 哈希固定选中一块设备，List 逐设备枚举后合并回调。 */
    const char *device;
    const char *libPath;   /* libkvapi_sim.so 路径，NULL 表示按默认路径搜索 */
    const char *keyspace;  /* 默认 "ubsio"，独占使用（每块设备上同名 keyspace） */
} kvu_params_t;

typedef struct kvu_ctx kvu_ctx_t; /* 不透明句柄；实际定义见 kvu_internal.h（全局作用域） */

/* 5. 枚举：前缀匹配的数据对象逐个回调（size/mtime 取自设备元数据），回调返回非 0 提前终止 */
typedef int (*kvu_list_cb)(void *user, const char *key, uint64_t size, uint64_t mtime);

#ifdef __cplusplus
}
#endif

/* 6 方法 + kvu_stop 保持 C 链接（符号名即 C ABI），声明置于
 * ock::bio::kvu 命名空间以匹配 kvu_store.cpp 的定义；调用方经 kvu:: 限定访问 */
namespace ock {
namespace bio {
namespace kvu {
#ifdef __cplusplus
extern "C" {
#endif

/* 1. 初始化：dlopen + dlsym（16 SNIA 符号 + 可选第 17 符号）+ 按设备列表逐块
 *    open_device + keyspace 保证 + 设备能力查询；任一设备失败则关闭已打开的设备。
 *    设备列表含空项、空白字符或重复设备名返回 BIO_INVALID_PARAM */
int kvu_init(const kvu_params_t *p, kvu_ctx_t **ctx);

/* 2. 读：从 payload 偏移 off 读取 len 字节至 buf（内部处理 512 对齐与越界交集语义） */
int kvu_get(kvu_ctx_t *ctx, const char *key, void *buf, uint32_t len, uint64_t off);

/* 3. 写：整对象覆盖写（单 KV upsert）。mtime 入参保留但忽略——写入时刻由虚拟对象
 *    存储侧记录，kvu_stat 查询 */
int kvu_put(kvu_ctx_t *ctx, const char *key, const void *val, uint32_t len, uint64_t mtime);

/* 4. 删：在 key 哈希选中的设备上删除；不存在返回 BIO_NOT_EXISTS */
int kvu_delete(kvu_ctx_t *ctx, const char *key);

/* 5. 元数据：对象总长与写入时刻（经第 17 符号 kvsim_get_kvp_meta）；
 *    不存在返回 BIO_NOT_EXISTS，载体无该符号返回 BIO_UFS_IOERR */
int kvu_stat(kvu_ctx_t *ctx, const char *key, uint64_t *size, uint64_t *mtime);

/* 6. 枚举：前缀匹配的数据对象逐个回调（size/mtime 取自设备元数据），回调返回非 0 提前终止。
 *    多设备：按设备编号依次枚举并合并回调；回调要求停止返回 BIO_OK 且不再枚举后续设备，
 *    某台设备枚举出错即停止并返回 BIO_UFS_IOERR */
int kvu_list(kvu_ctx_t *ctx, const char *prefix, kvu_list_cb cb, void *user);

/* 私有生命周期方法：关闭各设备的 keyspace 与设备（多设备时逆序）并释放资源，不占数据面方法位 */
void kvu_stop(kvu_ctx_t *ctx);

#ifdef __cplusplus
}
#endif
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // BOOSTIO_KVU_API_H
