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

#ifndef KVAPI_SIM_SNIA_H
#define KVAPI_SIM_SNIA_H

/*
 * SNIA KV Storage API C ABI 声明（libkvapi_sim 侧独立副本）。
 * 必须与 ubsio-boostio/src/underfs/kvu/kvu_snia.h 逐符号保持一致：
 * sim 供 kvu_driver dlsym 加载，两者导出同一符号面；16 个 SNIA 符号之外
 * 追加第 17 个 sim 私有符号 kvsim_get_kvp_meta（对象元数据通道）。
 */

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KVS_KEY_MAX_LEN 255
#define KVS_MASK_MAX_LEN 256

typedef struct kvs_device_s *kvs_device_handle_t;
typedef struct kvs_key_space_s *kvs_key_space_handle_t;
typedef uint64_t kvs_iterator_handle_t;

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

typedef struct {
    uint8_t *key;
    uint16_t length;
} kvs_key_t;

typedef struct {
    uint8_t *value;
    uint32_t length;
    uint32_t offset;
} kvs_value_t;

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

typedef struct {
    uint8_t kvs_delete_error;
} kvs_option_delete_t;

typedef struct {
    uint8_t keylen_fixed;
} kvs_option_iter_create_t;

typedef struct {
    uint32_t rsv;
} kvs_option_iter_next_t;

typedef struct {
    uint32_t maxKeyLen;
    uint32_t maxValueLen;
} kvs_device_info_t;

/* 与 kvu_snia.h 相同的 16 符号原型 */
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

kvs_result_t kvs_iterate_next(kvs_device_handle_t dev, kvs_iterator_handle_t iter, kvs_key_t *key,
                              kvs_value_t *value, const kvs_option_iter_next_t *option,
                              uint32_t *num_entries, void *private1, void *private2);

kvs_result_t kvs_delete_iterator(kvs_device_handle_t dev, kvs_iterator_handle_t iter,
                                 void *private1, void *private2);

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

#endif // KVAPI_SIM_SNIA_H
