/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
 *
 * ubs-io is licensed under the Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *      http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

#ifndef BOOSTIO_SHAREDSYSTEM_H
#define BOOSTIO_SHAREDSYSTEM_H

#include "local_system.h"

namespace ock {
namespace bio {
class SharedSystem : public LocalSystem {
public:
    BResult Init() noexcept override;

    void Stop() noexcept override;

    BResult Put(const char *key, const char *value, const size_t len) noexcept override;

    BResult Delete(const char *key) noexcept override;

    BResult Stat(const char *key, ObjStat &objStat) noexcept override;

    BResult PutWithSession(const UbsioKvObjectPut &request) noexcept override;

    BResult StatWithSession(const char *key, UbsioKvObjectStat &info) noexcept override;

    BResult Exist(const char *key) noexcept override;

private:
    BResult ReadValue(const char *key, char *value, size_t len, uint64_t off, size_t &realLen,
                      bool requireFullLength) noexcept override;

    BResult OpenValue(const char *key, int &fd, uint64_t &valueSize) const noexcept;

    BResult BuildFilePathForKey(const char *key, std::string &filePath) const noexcept;

    BResult WriteTemporaryFile(const std::string &hashHex, const char *value, size_t fileSize, const char *tail,
                               size_t tailSize, std::string &temporaryPath, std::string &finalPath) const noexcept;

    static int32_t WriteAndClose(int32_t fd, const char *value, size_t len, const char *tail, size_t tailSize) noexcept;

    BResult CreateTemporaryFile(const std::string &hashHex, std::string &leafPath, std::string &temporaryPath,
                                int32_t &fd) const noexcept;

    static BResult PublishFile(const std::string &temporaryPath, const std::string &finalPath) noexcept;

    static void CleanupTemporaryFile(const std::string &temporaryPath) noexcept;
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_SHAREDSYSTEM_H
