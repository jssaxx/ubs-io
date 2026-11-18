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

#ifndef UBSIO_KVC_H
#define UBSIO_KVC_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifndef UBSIO_KV_SESSION_LIMITS_DEFINED
#define UBSIO_KV_SESSION_LIMITS_DEFINED
enum {
    UBSIO_KV_MAX_SESSION_BYTES = 128,
    UBSIO_KV_SESSION_BUFFER_SIZE = UBSIO_KV_MAX_SESSION_BYTES + 1
};
#endif

#ifdef __cplusplus
#define UBSIO_OPTIONAL_SESSION = nullptr
extern "C" {
#else
#define UBSIO_OPTIONAL_SESSION
#endif

#ifndef UBSIO_UNDERFS_TYPE_DEFINED
#define UBSIO_UNDERFS_TYPE_DEFINED
typedef enum {
    UBSIO_UNDERFS_NONE = 0,
    UBSIO_UNDERFS_CEPH = 1,
    UBSIO_UNDERFS_HDFS = 2,
    UBSIO_UNDERFS_LOCAL = 3,
    UBSIO_UNDERFS_SHARED = 4,
    UBSIO_UNDERFS_BUTT
} UbsioUnderFsType;
#endif

#define UBSIO_RESOURCE_DISK_PATH_MAX_SIZE (256)
#define UBSIO_RESOURCE_MAX_DISK_NUM (16)

#ifndef UBSIO_KV_KEY_INFO_C_DEFINED
#define UBSIO_KV_KEY_INFO_C_DEFINED
#define UBSIO_KV_MAX_KEY_SIZE (256)
typedef struct {
    char key[UBSIO_KV_MAX_KEY_SIZE]; /* Null-terminated key; maximum key length is 255 bytes. */
    uint32_t keyLen;                 /* Key length in bytes, excluding the trailing null byte. */
    uint32_t reserved;               /* Reserved for ABI extension; callers must ignore it. */
    uint64_t valueLen;               /* Object value length in bytes. */
} UbsioKvKeyInfo;
#endif

#ifndef UBSIO_KV_BATCH_STAT_DEFINED
#define UBSIO_KV_BATCH_STAT_DEFINED
typedef struct {
    char key[UBSIO_KV_MAX_KEY_SIZE];
    uint32_t size;
    int32_t result;
} UbsioKvBatchStat;
#endif

typedef struct {
    uint16_t status;
    char path[UBSIO_RESOURCE_DISK_PATH_MAX_SIZE];
    uint64_t readBandwidth;
    uint64_t writeBandwidth;
    uint64_t totalBandwidth;
    uint8_t bandwidthValid;
    uint8_t reserved[7];
} UbsioDiskInfo;

typedef struct {
    uint64_t diskCap;
    uint64_t diskUsed;
    uint64_t memCap;
    uint64_t memUsed;
    uint32_t diskNum;
    uint32_t faultDiskNum;
    UbsioDiskInfo disks[UBSIO_RESOURCE_MAX_DISK_NUM];
} UbsioResourceInfo;

#ifndef UBSIO_META_EVENT_C_DEFINED
#define UBSIO_META_EVENT_C_DEFINED
typedef enum {
    UBSIO_META_RECOVER_C = 0,
    UBSIO_META_DELETE_C = 1,
} UbsioMetaEventTypeC;

typedef struct {
    int32_t type;
    const char *key;
    uint32_t keyLen;
} UbsioMetaEventC;

typedef void (*UbsioMetaEventCallbackC)(void *context, const UbsioMetaEventC *events, uint32_t count);
#endif

/**
 * @brief Initialize UBS-IO KV Cache
 *
 * @param devId            [in] device id, -1 means no ACL device binding and uses standalone device 0
 * @return 0 if successful
 */
int32_t UbsioKvCacheInit(int32_t devId);

/**
 * @brief Query the initialized UnderFS type.
 * @param type [out] Initialized UbsioUnderFsType value; unchanged on failure.
 * @return Zero on success; nonzero if the runtime or query interface is unavailable, or the pointer is invalid.
 */
int32_t UbsioGetUnderFsType(UbsioUnderFsType *type);

/**
 * @brief Get write cache and disk resource information managed by the local process.
 *
 * Configured block-device bandwidth is sampled for 200 ms from Linux block statistics and is reported in bytes
 * per second. When a partition is configured, only that partition's bandwidth is reported.
 * bandwidthValid distinguishes a valid zero value from a collection failure.
 * Disk status is 0 for normal and 1 for fault.
 *
 * @param info             [out] Write cache capacity/usage and per-disk information
 * @return 0 if successful
 */
int32_t UbsioGetResourceInfo(UbsioResourceInfo *info);

/**
 * @brief Register metadata events for MemCache Master metadata synchronization.
 *
 * DELETE events are reported only when UnderFS is disabled; RECOVER events are reported in either mode.
 * The events buffer and key pointers are only valid during the callback; the callee must copy keys if needed.
 * Passing nullptr unregisters the callback.
 */
int32_t UbsioKvCacheRegisterMetaEventCallback(UbsioMetaEventCallbackC callback, void *context);

/**
 * @brief Scan all valid objects currently stored in the UBS-IO write-cache disk tier.
 *
 * The snapshot includes objects recovered from BDM and objects written to disk after startup. Objects that only
 * reside in memory, have been deleted, or have been evicted from the disk tier are not returned. The returned array
 * is read-only and must be released with UbsioKvCacheFreeScanKeyResult before UbsioKvCacheExit.
 * Result ordering is unspecified. If no object is found, *items is NULL and *count is 0.
 * If *hasMore is true, release the current result and call this interface again to obtain the remaining objects.
 *
 * @param items            [out] Read-only snapshot allocated by UBS-IO
 * @param count            [out] Number of entries in items
 * @param hasMore          [out] true if more keys remain and the interface must be called again; otherwise false
 * @return 0 if successful
 */
int32_t UbsioKvCacheScanKey(const UbsioKvKeyInfo **items, uint64_t *count, bool *hasMore);

/**
 * @brief Release a snapshot returned by UbsioKvCacheScanKey.
 *
 * Passing NULL or an already-null result is allowed. On return, *items is set to NULL.
 */
void UbsioKvCacheFreeScanKeyResult(const UbsioKvKeyInfo **items);

/**
 * @brief Exit UBS-IO KV Cache
 */
void UbsioKvCacheExit(void);

/**
 * @brief Put data of object with key into UBS-IO KV Cache
 * This data operation default supports async
 *
 * @param key              [in] key of data, less than 256
 * @param buf              [in] data to be put
 * @param length           [in] data size
 * @param flags            [in] optional flags, reserved
 * @param session          [in] Optional null-terminated Session of at most 128 bytes; NULL or empty uses ordinary mode
 * @return 0 if successful
 */
int32_t UbsioKvCachePut(const char *key, void *buf, size_t length, uint32_t flags,
    const char *session UBSIO_OPTIONAL_SESSION);

/**
 * @brief Put multiple data objects into UBS-IO KV Cache
 * This data operation default supports async
 *
 * @param keys           [in] Array of keys for the data objects
 * @param keysCount      [in] Number of keys in the array
 * @param bufs           [in] Array of data buffers to be put
 * @param length         [in] Size of data buf in data buffers
 * @param results        [out] result of data to be put in data buffers
 * @param flags          [in] Optional flags, reserved
 * @param sessions       [in] Optional array matching keysCount; NULL or empty entries use ordinary mode
 * @return 0 if successful
 */
int32_t UbsioKvCacheBatchPut(const char **keys,
                             uint32_t keysCount,
                             void **bufs,
                             size_t *lengths,
                             int *results,
                             uint32_t flags,
                             const char *const *sessions UBSIO_OPTIONAL_SESSION);


/**
 * @brief Get data of object by key from UBS-IO KV Cache
 * This data operation default supports async
 *
 * @param key              [in] key of data, less than 256
 * @param buf              [in] data to be gotten
 * @param length           [in] data size
 * @param options          [in] options for get policy
 * @return 0 if successful
 */
int32_t UbsioKvCacheGet(const char *key, void *buf, size_t length, uint32_t flags);

/**
 * @brief Get multiple data objects by keys from UBS-IO KV Cache
 * This data operation default supports async
 *
 * @param keys           [in] Array of keys for the data objects
 * @param keysCount      [in] Number of keys in the array
 * @param bufs           [out] Array of data buffers to be get
 * @param length         [in] Size of data buf in data buffers
 * @param results        [out] result of data to be get in data buffers
 * @param flags          [in] Optional flags, reserved
 * @return 0 if successful
 */
int32_t UbsioKvCacheBatchGet(const char **keys,
                             uint32_t keysCount,
                             void **bufs,
                             size_t *lengths,
                             int *results,
                             uint32_t flags);

/**
 * @brief Get multiple data objects by keys from UBS-IO KV Cache
 * This data operation default supports async
 *
 * @param keys           [in] Array of keys for the data objects
 * @param keysCount      [in] Number of keys in the array
 * @param bufs           [out] Array of npu data buffers to be get
    bufs：{
            {key1_npu_buflayer_0, key1_npu_buflayer_1, ..., {key1_npu_buflayer_N}},
            {key2_npu_buflayer_0, key2_npu_buflayer_1},..., {key2_npu_buflayer_N}},
            ...,
            {keyM_npu_buflayer_0, keyM_npu_buflayer_1},..., {keyM_npu_buflayer_N}}
          }
 * @param length         [in] Size of data buf in data buffers
 * @param lengthsRows    [in] Number of rows in the lengths matrix
 * @param lengthsCols    [in] Number of columns in the lengths matrix
 * @param results        [out] result of data to be get in data buffers
 * @param flags          [in] Optional flags, reserved
 * @return 0 if successful
 */
int32_t UbsioKvCacheBatchGetDirect(const char **keys,
                                   uint32_t keysCount,
                                   void ***bufs,
                                   size_t **lengths,
                                   uint32_t lengthsRows,
                                   uint32_t lengthsCols,
                                   int *results,
                                   uint32_t flags);

/**
 * @brief Determine whether the key is within the UBS-IO KV Cache
 *
 * @param key              [in] key of data, less than 256
 * @param flags            [in] optional flags, reserved
 * @return 0 if successfully
 */
bool UbsioKvCacheExist(const char *key, uint32_t flags);

/**
 * @brief Determine whether the list of keys is within the UBS-IO KV Cache
 *
 * @param keys             [in] keys of data, the length of key is less than 256
 * @param keysCount        [in] Count of keys
 * @param results          [out] existence status list of keys in UBS-IO KV Cache
 * @return 0 if successfully
 */
int32_t UbsioKvCacheBatchExist(const char **keys, uint32_t keysCount, bool *results, uint32_t flags);

/**
 * @brief Delete the object with key from UBS-IO KV Cache
 *
 * @param key              [in] key of data, less than 256
 * @param flags            [in] optional flags, reserved
 * @return  0 if successful
 */
int32_t UbsioKvCacheDelete(const char *key, uint32_t flags);

/**
 * @brief Delete multiple keys from the UBS-IO KV Cache
 *
 * @param keys             [in] List of keys to be deleted from the UBS-IO KV Cache
 * @param keysCount        [in] Count of keys
 * @param results          [out] Results of each delete operation
 * @param flags            [in] Flags for the operation
 * @return 0 if successfully, positive value if error happens
 */
int32_t UbsioKvCacheBatchDelete(const char **keys, uint32_t keysCount, int32_t *results, uint32_t flags);

/**
 * @brief Get the length of object
 *
 * @param key              [in]  key of data, less than 256
 * @param length           [out] size of data
 * @param flags            [in]  optional flags, reserved
 * @return  0 if successful
 */
int32_t UbsioKvCacheGetLength(const char *key, size_t *length, uint32_t flags);

/**
 * @brief Get multiple keys length from the UBS-IO KV Cache
 *
 * @param keys             [in] List of keys whose lengths are queried from the UBS-IO KV Cache
 * @param keysCount        [in] Count of keys
 * @param lengths          [out] length of each get key
 * @param results          [out] Results of each get length operation
 * @param flags            [in] Flags for the operation
 * @return 0 if successfully, positive value if error happens
 */
int32_t UbsioKvCacheBatchGetLength(const char **keys, uint32_t keysCount, size_t *lengths, int32_t *results, uint32_t flags);

/**
 * @brief Query metadata for multiple keys from the UBS-IO KV Cache
 *
 * The request is forwarded to UBS-IO BioBatchStat in one batch. Each output entry contains the key, value size,
 * and per-key result. This API currently supports standalone mode only.
 *
 * @param keys             [in] Keys to query; each key must contain 1 to 255 bytes
 * @param keysCount        [in] Number of keys, in the range [1, 16384]
 * @param stats            [out] Key, value size, and result for each input key
 * @param flags            [in] Reserved; must be 0
 * @param sessions         [out] Optional buffer array matching keysCount;
 *                              each buffer needs UBSIO_KV_SESSION_BUFFER_SIZE bytes
 * @return 0 if the batch request is processed successfully, positive value if a batch-level error occurs
 */
int32_t UbsioKvCacheBatchStat(const char **keys, uint32_t keysCount, UbsioKvBatchStat *stats, uint32_t flags,
    char *const *sessions UBSIO_OPTIONAL_SESSION);

/**
 * @brief Free shm address within the UBS-IO KV Cache
 *
 * @param bufs             [in] Array of data buffers to be free
 * @param keys_count       [in] Count of keys
 * @return 0 if successfully
 */
int32_t UbsioKvCacheBatchFree(void **bufs, uint32_t keysCount);

#undef UBSIO_OPTIONAL_SESSION

#ifdef __cplusplus
}
#endif
#endif // UBSIO_KVC_H
