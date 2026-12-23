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

#ifndef BOOSTIO_KVUSYSTEM_H
#define BOOSTIO_KVUSYSTEM_H

#include "file_system.h"
#include "kvu/kvu_api.h"
#include "ufs_kv_direct.h"

namespace ock {
namespace bio {
/* KV SSD UnderFS 后端：FileSystem 接口到 kvu_* 的适配，并实现 KV 直连通道 UfsKvDirect。 */
class KvuSystem
    : public FileSystem
    , public UfsKvDirect {
public:
    BResult Init() override; /* kvu_init */
    void Stop() override;    /* kvu_stop */
    BResult Put(const char *key, const char *value, const size_t len) override;
    BResult Get(const char *key, char *value, const size_t len, const uint64_t off) override;
    BResult Delete(const char *key) override;
    BResult Stat(const char *key, ObjStat &objStat) override;
    BResult List(const char *prefix, std::unordered_map<std::string, ObjStat> &objStat) override;

    /* UfsKvDirect */
    BResult KvPut(const char *key, const char *value, const size_t len) override;
    BResult KvGet(const char *key, char *value, const size_t len, const uint64_t off) override;
    BResult KvDelete(const char *key) override;
    BResult KvStat(const char *key, uint64_t *size, uint64_t *mtime) override;
    BResult KvList(const char *prefix, UfsKvListCb cb, void *user) override;

private:
    kvu_ctx_t *mCtx{nullptr};
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_KVUSYSTEM_H
