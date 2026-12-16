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

#ifndef UBSIO_DISK_ALARM_H
#define UBSIO_DISK_ALARM_H

#include <stdint.h>

#define UBSIO_ALARM_MAX_DISKS 16
#define UBSIO_ALARM_PATH_SIZE 256
#define UBSIO_ALARM_WARN_USED 80
#define UBSIO_ALARM_CRITICAL_USED 100
#define UBSIO_ALARM_CONFIRM_SAMPLES 2
#define UBSIO_ALARM_FAILURE_LIMIT 3
#define UBSIO_ALARM_SPARE_LOW_BIT (1U << 0)
#define UBSIO_ALARM_TEMP_BIT (1U << 1)
#define UBSIO_ALARM_RELIABILITY_DEGRADED_BIT (1U << 2)
#define UBSIO_ALARM_MEDIA_READ_ONLY_BIT (1U << 3)
#define UBSIO_ALARM_VOLATILE_MEMORY_BACKUP_FAILED_BIT (1U << 4)
#define UBSIO_ALARM_PMR_READ_ONLY_OR_UNRELIABLE_BIT (1U << 5)
#define UBSIO_ALARM_HEALTH_BITS                                                                           \
    (UBSIO_ALARM_SPARE_LOW_BIT | UBSIO_ALARM_RELIABILITY_DEGRADED_BIT | UBSIO_ALARM_MEDIA_READ_ONLY_BIT | \
     UBSIO_ALARM_VOLATILE_MEMORY_BACKUP_FAILED_BIT | UBSIO_ALARM_PMR_READ_ONLY_OR_UNRELIABLE_BIT)

enum UbsioDiskSampleStatus
{
    UBSIO_DISK_INITIALIZING,
    UBSIO_DISK_OK,
    UBSIO_DISK_STALE,
    UBSIO_DISK_UNAVAILABLE,
    UBSIO_DISK_UNSUPPORTED,
    UBSIO_DISK_PERMISSION_DENIED
};

enum UbsioDiskAlarmRule
{
    UBSIO_ALARM_ENDURANCE,
    UBSIO_ALARM_REPLACE,
    UBSIO_ALARM_HEALTH,
    UBSIO_ALARM_TEMPERATURE,
    UBSIO_ALARM_MEDIA,
    UBSIO_ALARM_COLLECTION,
    UBSIO_ALARM_RULE_COUNT
};

typedef struct {
    uint64_t low;
    uint64_t high;
} UbsioSmartCounter;

typedef struct {
    uint64_t since; /* Zero means inactive. */
    uint64_t confirmed;
} UbsioDiskAlarmTime;

typedef struct {
    char controller[UBSIO_ALARM_PATH_SIZE];
    char serial[64];
    UbsioSmartCounter mediaErrors, dataUnitsWritten, mediaBefore, mediaAfter, mediaDelta;
    UbsioDiskAlarmTime alarms[UBSIO_ALARM_RULE_COUNT];
    uint64_t attempted, lastSuccess;
    uint32_t failures, reserved1, enduranceConfirmedSamples, reserved2;
    int32_t error;
    uint8_t status, percentageUsed, criticalWarning, availableSpare, spareThreshold;
    uint8_t reserved[7];
} UbsioDiskAlarmDevice;

typedef struct {
    char path[UBSIO_ALARM_PATH_SIZE];
    uint32_t deviceIndex;
    uint32_t reserved;
} UbsioDiskAlarmPath;

typedef struct UbsioDiskAlarmSnapshot {
    uint64_t generation;
    uint32_t pid, slot, deviceCount, pathCount;
    UbsioDiskAlarmDevice devices[UBSIO_ALARM_MAX_DISKS];
    UbsioDiskAlarmPath paths[UBSIO_ALARM_MAX_DISKS];
} UbsioDiskAlarmSnapshot;

#ifdef __cplusplus
extern "C++" {
#include <errno.h>
#include <algorithm>
#include <string>

inline std::string UbsioSmartCounterText(UbsioSmartCounter counter)
{
    auto value = (static_cast<__uint128_t>(counter.high) << 64U) | counter.low;
    std::string text;
    do {
        text += static_cast<char>('0' + value % 10U);
        value /= 10U;
    } while (value != 0);
    std::reverse(text.begin(), text.end());
    return text;
}

inline const char *UbsioDiskSampleStatusName(uint8_t status)
{
    const char *const names[] = {"initializing", "ok", "stale", "unavailable", "unsupported", "permission_denied"};
    return status < sizeof(names) / sizeof(names[0]) ? names[status] : "unavailable";
}

inline const char *UbsioDiskAlarmRuleName(unsigned rule)
{
    const char *const names[] = {"endurance_warning", "endurance_critical", "device_health",
                                 "temperature",       "media_errors",       "collection_failure"};
    return names[rule];
}

inline const char *UbsioDiskAlarmErrorName(int32_t error)
{
    if (error > 0) {
        return "nvme_status";
    }
    switch (error) {
        case -EACCES:
        case -EPERM:
            return "permission";
        case -ENODEV:
        case -ENOENT:
            return "device_unavailable";
        case -ETIMEDOUT:
            return "timeout";
        case -EOPNOTSUPP:
            return "unsupported";
        default:
            return "io_error";
    }
}
} // extern "C++"
#endif

#endif
