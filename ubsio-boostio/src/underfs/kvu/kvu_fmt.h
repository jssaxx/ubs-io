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

#ifndef BOOSTIO_KVU_FMT_H
#define BOOSTIO_KVU_FMT_H

/* kvu 设备键映射与对齐常量（无盘上格式） */

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>

#include "kvu_snia.h"

namespace ock {
namespace bio {
namespace kvu {
/* 设备读偏移的对齐粒度 */
constexpr uint32_t KVU_SNIA_ALIGN = 512;
/* 用户 key 上限，等于设备 key 上限 */
constexpr uint32_t KVU_USER_KEY_MAX = KVS_KEY_MAX_LEN;
/* 设备 key 最小长度 */
constexpr uint32_t KVU_DEV_KEY_MIN = 4;

constexpr uint32_t KVU_KEY_MAX = KVS_KEY_MAX_LEN;

/* 设备键：用户 key 不足 4 字节时右填 '\0'（用户 key 无内嵌 '\0'，映射保持单射）。
 * out 容量须不小于 KVU_KEY_MAX；返回设备键长度。 */
inline uint32_t EncDevKey(const char *key, uint32_t keyLen, uint8_t *out)
{
    uint32_t devLen = keyLen < KVU_DEV_KEY_MIN ? KVU_DEV_KEY_MIN : keyLen;
    memset(out, 0, devLen);
    memcpy(out, key, keyLen);
    return devLen;
}

/* 设备编号 = std::hash<std::string>(key) % 设备数，同一 key 恒定选中同一设备。
 * std::hash 的取值随标准库实现变化：更换编译器或标准库版本后，设备上已有数据需重新写入。
 * devCount >= 1，由 kvu_init 保证。 */
inline uint32_t KvuDevIndexOf(const char *key, uint32_t keyLen, uint32_t devCount)
{
    return static_cast<uint32_t>(std::hash<std::string>{}(std::string(key, keyLen)) % devCount);
}
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // BOOSTIO_KVU_FMT_H
