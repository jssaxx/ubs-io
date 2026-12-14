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

#include <gtest/gtest.h>
#include <unistd.h>
#include <cerrno>
#include "disk_resource_monitor.h"

using ock::bio::DiskResourceMonitor;

namespace {
constexpr size_t SMART_LOG_BYTES = 512;
constexpr size_t CRITICAL_WARNING_BYTE = 0;
constexpr size_t AVAILABLE_SPARE_BYTE = 3;
constexpr size_t SPARE_THRESHOLD_BYTE = 4;
constexpr size_t PERCENTAGE_USED_BYTE = 5;
constexpr size_t DATA_UNITS_WRITTEN_BYTE = 48;
constexpr size_t MEDIA_ERRORS_BYTE = 160;
constexpr uint8_t RELIABILITY_DEGRADED_BIT = 1U << 2U;
} // namespace

TEST(DiskAlarmTest, DisabledDiskCachePublishesEmptySnapshot)
{
    const uint32_t slot = 2;
    const std::vector<std::string> paths;
    std::mutex pathsMutex;
    DiskResourceMonitor monitor;
    ASSERT_EQ(monitor.StartAlarm(false, paths, pathsMutex, slot), 0);
    const auto snapshot = monitor.GetAlarmSnapshot();
    ASSERT_NE(snapshot, nullptr);
    EXPECT_EQ(snapshot->pid, static_cast<uint32_t>(getpid()));
    EXPECT_EQ(snapshot->slot, slot);
    EXPECT_EQ(snapshot->deviceCount, 0U);
    EXPECT_EQ(snapshot->pathCount, 0U);
    EXPECT_EQ(snapshot->generation, 0U);
    monitor.StopAlarm();
    EXPECT_EQ(monitor.GetAlarmSnapshot(), nullptr);
}

// Only a successful SMART sample maps to zero. A missing path must discard the previous reading.
TEST(DiskAlarmTest, FillHealthDistinguishesMissingAndSuccessfulSamples)
{
    constexpr uint8_t percentageUsed = 81;
    UbsioDiskAlarmSnapshot snapshot{};
    snapshot.deviceCount = 1;
    snapshot.pathCount = 1;
    snapshot.paths[0].path[0] = 'a';
    DiskResourcesDesc disk{};
    disk.path[0] = 'a';
    DiskResourceMonitor::FillHealth(snapshot, &disk, 1);
    EXPECT_EQ(disk.health.sampleStatus, UBSIO_DISK_HEALTH_INITIALIZING);

    auto &device = snapshot.devices[0];
    device.status = UBSIO_DISK_OK;
    device.percentageUsed = percentageUsed;
    device.alarms[UBSIO_ALARM_ENDURANCE].since = 1;
    DiskResourceMonitor::FillHealth(snapshot, &disk, 1);
    EXPECT_EQ(disk.health.sampleStatus, 0U);
    EXPECT_EQ(disk.health.percentageUsed, percentageUsed);
    EXPECT_EQ(disk.health.alarmFlags, UBSIO_DISK_ALARM_ENDURANCE_WARNING);

    device.status = UBSIO_DISK_STALE;
    DiskResourceMonitor::FillHealth(snapshot, &disk, 1);
    EXPECT_EQ(disk.health.sampleStatus, UBSIO_DISK_HEALTH_STALE);
    EXPECT_EQ(disk.health.percentageUsed, percentageUsed);

    snapshot.pathCount = 0;
    DiskResourceMonitor::FillHealth(snapshot, &disk, 1);
    EXPECT_EQ(disk.health.sampleStatus, UBSIO_DISK_HEALTH_ABSENT);
    EXPECT_EQ(disk.health.percentageUsed, 0U);
    EXPECT_EQ(disk.health.alarmFlags, 0U);
}

TEST(DiskAlarmTest, EnduranceUpgradeAndSamplingRecovery)
{
    UbsioDiskAlarmDevice disk{};
    ock::bio::DiskAlarmCounters counters{};
    uint8_t log[SMART_LOG_BYTES]{};
    uint64_t now = 0;
    auto sample = [&](uint8_t used) {
        log[PERCENTAGE_USED_BYTE] = used;
        DiskResourceMonitor::UpdateAlarm(disk, counters, log, 0, ++now);
    };
    auto &warning = disk.alarms[UBSIO_ALARM_ENDURANCE];
    auto &replace = disk.alarms[UBSIO_ALARM_REPLACE];
    auto &collection = disk.alarms[UBSIO_ALARM_COLLECTION];

    sample(0);
    EXPECT_EQ(disk.status, UBSIO_DISK_OK);
    sample(79);
    sample(80);
    EXPECT_EQ(warning.since, 0U);
    sample(99);
    EXPECT_EQ(warning.since, now);
    for (uint32_t failures = 0; failures < 3U; ++failures) {
        DiskResourceMonitor::UpdateAlarm(disk, counters, nullptr, -EIO, ++now);
    }
    EXPECT_EQ(disk.status, UBSIO_DISK_STALE);
    EXPECT_EQ(disk.percentageUsed, 99);
    EXPECT_EQ(disk.enduranceConfirmedSamples, 2U);
    EXPECT_NE(warning.since, 0U);
    EXPECT_EQ(collection.since, now);
    sample(80);
    EXPECT_NE(warning.since, 0U);
    EXPECT_EQ(collection.since, 0U);
    sample(100);
    EXPECT_EQ(replace.since, now);
    sample(101);
    sample(255);
    EXPECT_EQ(replace.confirmed, now);
    sample(0);
    EXPECT_EQ(replace.since, 0U);
}

TEST(DiskAlarmTest, MediaDeltaAndHealthEvidence)
{
    UbsioDiskAlarmDevice disk{};
    ock::bio::DiskAlarmCounters counters{};
    uint8_t log[SMART_LOG_BYTES]{};
    log[CRITICAL_WARNING_BYTE] = UBSIO_ALARM_TEMP_BIT | RELIABILITY_DEGRADED_BIT;
    log[AVAILABLE_SPARE_BYTE] = 5;
    log[SPARE_THRESHOLD_BYTE] = 10;
    log[MEDIA_ERRORS_BYTE] = 3;
    log[MEDIA_ERRORS_BYTE + sizeof(uint64_t)] = 1;
    log[DATA_UNITS_WRITTEN_BYTE + sizeof(uint64_t)] = 2;
    DiskResourceMonitor::UpdateAlarm(disk, counters, log, 0, 1);
    EXPECT_EQ(disk.alarms[UBSIO_ALARM_HEALTH].since, 1U);
    EXPECT_EQ(disk.alarms[UBSIO_ALARM_TEMPERATURE].since, 1U);
    EXPECT_EQ(disk.dataUnitsWritten.high, 2U);
    EXPECT_EQ(disk.alarms[UBSIO_ALARM_MEDIA].since, 0U);
    log[MEDIA_ERRORS_BYTE] = 5;
    DiskResourceMonitor::UpdateAlarm(disk, counters, log, 0, 2);
    EXPECT_EQ(disk.mediaBefore.high, 1U);
    EXPECT_EQ(disk.mediaBefore.low, 3U);
    EXPECT_EQ(disk.mediaAfter.low, 5U);
    EXPECT_EQ(disk.mediaDelta.low, 2U);
    log[MEDIA_ERRORS_BYTE + sizeof(uint64_t)] = 0;
    DiskResourceMonitor::UpdateAlarm(disk, counters, log, 0, 3);
    EXPECT_EQ(disk.alarms[UBSIO_ALARM_MEDIA].since, 0U);
    DiskResourceMonitor::UpdateAlarm(disk, counters, log, 0, 4);
    EXPECT_EQ(disk.alarms[UBSIO_ALARM_MEDIA].since, 0U);
    DiskResourceMonitor::UpdateAlarm(disk, counters, log, 0, 5);
    EXPECT_EQ(disk.alarms[UBSIO_ALARM_MEDIA].since, 0U);
}
