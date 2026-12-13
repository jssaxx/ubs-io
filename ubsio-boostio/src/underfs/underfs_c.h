/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2022-2022. All rights reserved.
*/

#ifndef BOOSTIO_UNDERFS_C_H
#define BOOSTIO_UNDERFS_C_H

#include <stdint.h>
#include <time.h>
#include "file_system.h"
#include "underfs_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_KEY_SIZE (256)
typedef struct {
    char key[MAX_KEY_SIZE];
    uint32_t size;
    time_t time;
} ObjStatInfo;

typedef struct {
    const char *cfgPath;
    const char *cluster;
    const char *user;
    const char *poolName;
} CephConfig;

typedef struct {
    const char *nameNode;
    const char *workingPath;
} HdfsConfig;

typedef struct {
    const char *device;
    const char *libPath;
    const char *keyspace;
    int32_t enable; /* KV 语义模式开关（bio.kvu.kv.enable）；尾部追加，C ABI 同仓自洽 */
} KvuConfig;

typedef struct {
    const char *underFsType;
    CephConfig cephConfig;
    HdfsConfig hdfsConfig;
    KvuConfig kvuConfig;
} UnderFsConfigInfo;

int32_t UfsInit();

void UfsStop();

int32_t UfsPut(const char *key, const char *value, const size_t len);

int32_t UfsGet(const char *key, char *value, const size_t len, const uint64_t off);

int32_t UfsDelete(const char *key);

int32_t UfsStat(const char *key, ObjStatInfo *objStat);

int32_t UfsList(const char *prefix, ObjStatInfo **objStat, int *objNum);

void UfsInitUnderFsConfig(UnderFsConfigInfo config);

/* ---- KV 直连通道（KV 语义模式，设计文档第 3.1 节）----
 * 绕过 FileSystem 文件语义接口，直连 kvu_* 原生 KV API。
 * 通道未开启（enable=false 或后端非 kvu）时各方法返回 BIO_UFS_KV_UNSUPPORTED；
 * 能力探测用 UfsKvEnabled。仅 kvu 后端支持，ceph/hdfs 天然不实现。 */

/* List 流式回调：key 保证 '\0' 结尾；回调返回非 0 提前终止 */
typedef int32_t (*UfsKvListCb)(void *user, const char *key, uint64_t size, uint64_t mtime);

/* 能力查询：通道可用返回 1，不可用返回 0 */
int32_t UfsKvEnabled();

/* 写：整对象覆盖写（单 KV upsert），mtime 由虚拟对象存储侧记录 */
int32_t UfsKvPut(const char *key, const char *value, const size_t len);

/* 读：从 payload 偏移 off 读取 len 字节至 value */
int32_t UfsKvGet(const char *key, char *value, const size_t len, const uint64_t off);

/* 删：在 key 哈希选中的设备上删除；不存在返回 BIO_NOT_EXISTS */
int32_t UfsKvDelete(const char *key);

/* 元数据：对象总长与写入时刻（原生 KV 契约，mtime 显式返回，无文件语义过滤） */
int32_t UfsKvStat(const char *key, uint64_t *size, uint64_t *mtime);

/* 枚举：前缀匹配逐个回调（size/mtime 取自设备元数据），流式无封顶，回调返回非 0 提前终止 */
int32_t UfsKvList(const char *prefix, UfsKvListCb cb, void *user);

#ifdef __cplusplus
}
#endif
#endif // BOOSTIO_UNDERFS_C_H
