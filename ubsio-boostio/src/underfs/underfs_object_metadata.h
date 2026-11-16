/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.

 * ubs-io is licensed under the Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *      http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

#include <stdint.h>
#include "bio_session.h"

#ifndef UBSIO_KV_OBJECT_METADATA_DEFINED
#define UBSIO_KV_OBJECT_METADATA_DEFINED
typedef struct {
    uint64_t size;
    uint32_t sessionLen;
    char sessionId[UBSIO_KV_MAX_SESSION_BYTES];
    int32_t result;
} UbsioKvObjectStat;

typedef struct {
    const char *key;
    const void *value;
    uint64_t size;
    const char *sessionId;
    uint32_t sessionLen;
    int32_t result;
} UbsioKvObjectPut;

#endif
