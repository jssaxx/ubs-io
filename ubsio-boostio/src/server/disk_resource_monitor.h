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

#ifndef DISK_RESOURCE_MONITOR_H
#define DISK_RESOURCE_MONITOR_H

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "bio_c.h"
#include "ubsio_disk_alarm.h"

namespace ock {
namespace bio {

struct DiskAlarmCounters {
    uint32_t enduranceSamples = 0;
    uint32_t mediaQuietSamples = 0;
};

class DiskResourceMonitor {
public:
    ~DiskResourceMonitor();

    static void Query(DiskResourcesDesc *disks, uint16_t &diskNum);

    static void FillHealth(const UbsioDiskAlarmSnapshot &snapshot, DiskResourcesDesc *disks, uint16_t diskNum);

    int32_t StartAlarm(bool hasDiskCache, const std::vector<std::string> &paths, std::mutex &pathsMutex, uint32_t slot);

    void StopAlarm();

    std::shared_ptr<const UbsioDiskAlarmSnapshot> GetAlarmSnapshot() const;

    static void UpdateAlarm(UbsioDiskAlarmDevice &disk, DiskAlarmCounters &counters, const uint8_t *log, int32_t error,
                            uint64_t now);

private:
    using AlarmCounters = std::array<DiskAlarmCounters, UBSIO_ALARM_MAX_DISKS>;
    void SampleAlarm(const std::vector<std::string> &paths, std::mutex &pathsMutex, AlarmCounters &counters);

    void PollAlarm(const std::vector<std::string> &paths, std::mutex &pathsMutex);
    mutable std::mutex mAlarmMutex;
    std::condition_variable mAlarmWake;
    std::atomic<bool> mAlarmStopping{false};
    std::thread mAlarmThread;
    std::shared_ptr<const UbsioDiskAlarmSnapshot> mAlarmSnapshot;
};

} // namespace bio
} // namespace ock

#endif // DISK_RESOURCE_MONITOR_H
