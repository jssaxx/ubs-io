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

/*
 * kvu 设备键映射与对齐常量（仅最小键映射，无盘上格式）。
 * 对象语义（元数据、大值直存、覆盖原子性）由 libkvapi_sim 虚拟对象存储承载，
 * 本文件不承载任何盘上格式知识。
 */

#include <cstdint>
#include <cstring>

#include "kvu_snia.h"

namespace ock {
namespace bio {
namespace kvu {
/* SNIA retrieve offset 对齐粒度：kvu_get 的 align-down 依据 */
constexpr uint32_t KVU_SNIA_ALIGN = 512;
/* UBSIO key 上限 = 设备 key 硬上限（无续块键后缀预算） */
constexpr uint32_t KVU_USER_KEY_MAX = KVS_KEY_MAX_LEN;
/* SNIA 设备 key 最小长度：不足 4 字节的用户 key 以 '\0' 右填充（映射保持单射） */
constexpr uint32_t KVU_DEV_KEY_MIN = 4;

constexpr uint32_t KVU_KEY_MAX = KVS_KEY_MAX_LEN;

/* 设备键：用户 key 原样，不足 4 字节右填 '\0'（单射映射）。
 * 用户 key 为 C 字符串（strlen 计长，无内嵌 '\0'），右填充不破坏单射；
 * List/回调侧按 C 字符串语义自然恢复用户键长。
 * out 容量须 >= KVU_KEY_MAX（255）。返回设备键长度。 */
inline uint32_t EncDevKey(const char *key, uint32_t keyLen, uint8_t *out)
{
    uint32_t devLen = keyLen < KVU_DEV_KEY_MIN ? KVU_DEV_KEY_MIN : keyLen;
    memset(out, 0, devLen);
    memcpy(out, key, keyLen);
    return devLen;
}
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // BOOSTIO_KVU_FMT_H
