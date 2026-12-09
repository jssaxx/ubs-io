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

#ifndef BOOSTIO_KVU_SNIA_H
#define BOOSTIO_KVU_SNIA_H

/*
 * SNIA KV Storage API 主机侧 C ABI 声明（kvu 后端实际使用的最小子集）。
 * 声明以 OpenMPDK/KVSSD kv_api.h 为蓝本；本文件仅声明 kvu dlsym 的 16 个 SNIA
 * 符号所需类型与原型，不含完整 SNIA 头；16 个 SNIA 符号之外追加第 17 个 sim 私有
 * 符号 kvsim_get_kvp_meta（对象元数据通道，非 SNIA 标准）。SNIA 真机不在接入范围，
 * 若后续恢复真机路径须以真实 kv_api.h 逐符号比对并评估第 17 符号的降级语义。
 * 注意：libkvapi_sim（test/external_libs/kvapi_sim/kv_snia.h）持有同一符号面的独立副本，
 * 两份声明必须逐符号保持一致。
 */

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SNIA key 长度硬上限（字节） */
#define KVS_KEY_MAX_LEN 255
/* 迭代器掩码长度上限（字节，首字节 256 种组合） */
#define KVS_MASK_MAX_LEN 256

/* 不透明句柄 */
typedef struct kvs_device_s *kvs_device_handle_t;
typedef struct kvs_key_space_s *kvs_key_space_handle_t;
typedef uint64_t kvs_iterator_handle_t;

/* 设备级返回码。取值为本方案自洽枚举：sim 与 kvu_driver 共享同一份映射；
 * 真机接入时以真实 kv_api.h 枚举值对齐（错误码映射不受影响）。 */
typedef enum {
    KVS_SUCCESS = 0,
    KVS_ERR_KEY_NOT_EXIST = 1,
    KVS_ERR_KS_EXIST = 2,
    KVS_ERR_KS_NOT_EXIST = 3,
    KVS_ERR_DEV_NOT_EXIST = 4,
    KVS_ERR_SYS_IO = 5,
    KVS_ERR_KS_CAPACITY = 6,
    KVS_ERR_ITERATOR_BUSY = 7,
    KVS_ERR_ITERATOR_EXPIRED = 8,
    KVS_ERR_OPTION_INVALID = 9,
    KVS_ERR_KEY_LEN_INVALID = 10,
    KVS_ERR_VALUE_LEN_INVALID = 11,
    KVS_ERR_VALUE_OFFSET_INVALID = 12,
    KVS_ERR_VALUE_BUFFER_SMALL = 13,
    KVS_ERR_NOT_INITIALIZED = 14,
    KVS_ERR_DEV_OPENED = 15,
    KVS_ERR_MAX_ITERATORS = 16,
    KVS_ERR_MALLOC_FAIL = 17
} kvs_result_t;

/* 键描述：key 为设备级字节串（非 C 字符串，可含 '\0'） */
typedef struct {
    uint8_t *key;
    uint16_t length;
} kvs_key_t;

/* 值描述：store 时 length 为输入长度；retrieve 时 length 为缓冲容量（输入）
 * 与实际读到长度（输出），offset 必须按 512 对齐。 */
typedef struct {
    uint8_t *value;
    uint32_t length;
    uint32_t offset;
} kvs_value_t;

/* 存储选项：KVS_STORE_POST = upsert（仅使用默认选项） */
typedef enum {
    KVS_STORE_POST = 0,
    KVS_STORE_NOOVERWRITE = 1,
    KVS_STORE_UPDATE_ONLY = 2,
    KVS_STORE_APPEND = 3
} kvs_store_option_t;

typedef struct {
    kvs_store_option_t stg;
} kvs_option_store_t;

typedef struct {
    uint32_t rsv;
} kvs_option_retrieve_t;

/* 删除选项：kvs_delete_error = 1 时缺键返回 KVS_ERR_KEY_NOT_EXIST（对齐 Ceph 语义） */
typedef struct {
    uint8_t kvs_delete_error;
} kvs_option_delete_t;

/* 迭代器创建选项：mask 全 0 视为全量枚举；keylen_fixed = 0 时逐条输出
 * [uint32 klen][key bytes]（KVSSD 模拟器已确认格式） */
typedef struct {
    uint8_t keylen_fixed;
} kvs_option_iter_create_t;

typedef struct {
    uint32_t rsv;
} kvs_option_iter_next_t;

/* 设备能力信息 */
typedef struct {
    uint32_t maxKeyLen;   /* SNIA 上限 255 */
    uint32_t maxValueLen; /* 与 kvs_get_max_value_length 一致 */
} kvs_device_info_t;

/* ---- kvu dlsym 的 16 个符号 ---- */

kvs_result_t kvs_open_device(const char *device_name, kvs_device_handle_t *dev);
kvs_result_t kvs_close_device(kvs_device_handle_t dev);

kvs_result_t kvs_get_device_info(kvs_device_handle_t dev, kvs_device_info_t *info);
kvs_result_t kvs_get_max_value_length(kvs_device_handle_t dev, uint32_t *max_value_len);

kvs_result_t kvs_create_key_space(kvs_device_handle_t dev, const char *name, uint16_t name_len,
                                  void *private1, void *private2);
kvs_result_t kvs_open_key_space(kvs_device_handle_t dev, const char *name, uint16_t name_len,
                                kvs_key_space_handle_t *ks, void *private1, void *private2);
kvs_result_t kvs_close_key_space(kvs_device_handle_t dev, kvs_key_space_handle_t ks,
                                 void *private1, void *private2);

kvs_result_t kvs_store_kvp(kvs_device_handle_t dev, kvs_key_space_handle_t ks, const kvs_key_t *key,
                           const kvs_value_t *value, const kvs_option_store_t *option,
                           void *private1, void *private2);

kvs_result_t kvs_retrieve_kvp(kvs_device_handle_t dev, kvs_key_space_handle_t ks, const kvs_key_t *key,
                              kvs_value_t *value, const kvs_option_retrieve_t *option,
                              void *private1, void *private2);

kvs_result_t kvs_delete_kvp(kvs_device_handle_t dev, kvs_key_space_handle_t ks, const kvs_key_t *key,
                            const kvs_option_delete_t *option, void *private1, void *private2);

kvs_result_t kvs_create_iterator(kvs_device_handle_t dev, kvs_key_space_handle_t ks,
                                 const kvs_key_t *mask, const kvs_option_iter_create_t *option,
                                 kvs_iterator_handle_t *iter, void *private1, void *private2);

/* 每次返回 1 条：key->key 缓冲承载 [uint32 klen][key bytes]（keylen_fixed=false） */
kvs_result_t kvs_iterate_next(kvs_device_handle_t dev, kvs_iterator_handle_t iter, kvs_key_t *key,
                              kvs_value_t *value, const kvs_option_iter_next_t *option,
                              uint32_t *num_entries, void *private1, void *private2);

kvs_result_t kvs_delete_iterator(kvs_device_handle_t dev, kvs_iterator_handle_t iter,
                                 void *private1, void *private2);

/* kvs_malloc 宏的底层符号，alignment 按设备要求（kvu 用 4096） */
void *_kvs_malloc(size_t size, size_t alignment, const char *file);
void *_kvs_zalloc(size_t size, size_t alignment, const char *file);
void _kvs_free(void *ptr, const char *file);

/* ---- sim 私有扩展：第 17 符号（非 SNIA 标准；对象元数据通道） ---- */

typedef struct {
    uint32_t value_len; /* 对象总长度（字节） */
    uint32_t rsv;       /* 保留对齐 */
    uint64_t mtime;     /* 写入时刻（秒，store 时由虚拟对象存储记录） */
} kvsim_kvp_meta_t;

kvs_result_t kvsim_get_kvp_meta(kvs_device_handle_t dev, kvs_key_space_handle_t ks,
                                const kvs_key_t *key, kvsim_kvp_meta_t *meta);

#ifdef __cplusplus
}
#endif

#endif // BOOSTIO_KVU_SNIA_H
