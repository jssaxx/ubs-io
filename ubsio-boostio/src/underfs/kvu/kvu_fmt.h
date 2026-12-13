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

/* ---- 多设备：key → 设备编号的固定哈希 ----
 * 设备编号 = KvuHashKey(key) % 设备数；Put/Get/Delete/Stat 对同一 key 恒定选中同一设备，
 * kvu 层不保存任何 key 的放置记录。哈希对象为用户 key 的原始字节（右填充前）。
 * FNV-1a 64 之后必须做 murmur3 fmix64 终混：FNV-1a 的低 k 位只混合各字节的低 k 位，
 * 直接取余会让“仅高几位不同的字符不同”的 key（如 obj/a 与 obj/i）全部落到同一设备。
 * 算法一经发布即固定：设备列表（个数与顺序）不变时，同一 key 的归属不变。 */
inline uint64_t KvuHashKey(const char *key, uint32_t keyLen)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (uint32_t i = 0; i < keyLen; i++) {
        h ^= static_cast<uint64_t>(static_cast<uint8_t>(key[i]));
        h *= 0x100000001b3ULL;
    }
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

/* 设备编号（devCount >= 1；调用方 kvu_init 已保证至少打开一块设备） */
inline uint32_t KvuDevIndexOf(const char *key, uint32_t keyLen, uint32_t devCount)
{
    return static_cast<uint32_t>(KvuHashKey(key, keyLen) % devCount);
}
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // BOOSTIO_KVU_FMT_H
