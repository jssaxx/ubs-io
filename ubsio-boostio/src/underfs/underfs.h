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

#ifndef BOOSTIO_UNDERFS_H
#define BOOSTIO_UNDERFS_H

#include <memory>
#include "bio_ref.h"
#include "file_system.h"
#include "file_system_factory.h"
#include "underfs_c.h"
#include "underfs_config.h"
#include "ufs_kv_direct.h"

namespace ock {
namespace bio {
using UnderFsPtr = std::shared_ptr<FileSystem>;
class UnderFs {
public:
    using ObjStat = FileSystem::ObjStat;

    static void InitUnderFsConfig(BioConfig::UnderFsConfig config)
    {
        UnderFsConfig::Initialize(config);
    }

    static std::shared_ptr<FileSystem> &Instance()
    {
        static std::shared_ptr<FileSystem> instance = FileSystemFactory::CreateFileSystem(GetUnderFsType());
        return instance;
    }

    /* KV 直连通道闸门（设计文档第 3.1 节）：enable 且实例实现 UfsKvDirect（即 kvu 后端）
     * 时返回通道指针，否则返回空——文件语义路径完全不受影响。
     * 后端类型检查由 dynamic_cast 隐含完成（仅 KvuSystem 实现该接口）。 */
    static std::shared_ptr<UfsKvDirect> KvDirect()
    {
        auto conf = UnderFsConfig::Instance();
        if (conf == nullptr || !conf->GetUnderFsConfig().kvuConfig.enable) {
            return nullptr;
        }
        return std::dynamic_pointer_cast<UfsKvDirect>(Instance());
    }

private:
    static std::string GetUnderFsType()
    {
#ifdef DEBUG_UT
        return LOCAL_SYSTEM;
#else
        auto instance = UnderFsConfig::Instance();
        if (instance == nullptr) {
            return "";
        }
        return instance->GetUnderFsConfig().underFsType;
#endif
    }
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_UNDERFS_H
