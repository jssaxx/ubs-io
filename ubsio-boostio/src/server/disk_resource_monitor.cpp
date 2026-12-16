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

#include "disk_resource_monitor.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/nvme_ioctl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <functional>
#include <map>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "bdm_core.h"
#include "bio_config_instance.h"
#include "bio_file_util.h"
#include "bio_log.h"

namespace {
constexpr uint64_t SECTOR_SIZE_BYTES = 512;
constexpr uint32_t BANDWIDTH_SAMPLE_INTERVAL_MS = 200;

struct DiskIoSnapshot {
    bool valid = false;
    uint64_t sectorsRead = 0;
    uint64_t sectorsWritten = 0;
};

bool GetBandwidthSysPath(const std::string &diskPath, std::string &sysPath)
{
    errno = 0;
    if (!ock::bio::FileUtil::GetBlockDeviceSysPath(diskPath, sysPath)) {
        int error = errno;
        LOG_WARN("Resolve bandwidth sysfs path failed, diskPath:" << diskPath << ", errno:" << error
                                                                  << ", error:" << std::strerror(error) << ".");
        return false;
    }
    if (sysPath.compare(0, 5, "/sys/") != 0) {
        LOG_WARN("Disk bandwidth is unavailable because path is not a block device, diskPath:"
                 << diskPath << ", resolvedPath:" << sysPath << ".");
        return false;
    }
    return true;
}

DiskIoSnapshot ReadDiskIoSnapshot(const std::string &diskPath, const std::string &sysPath)
{
    errno = 0;
    std::ifstream statFile(sysPath + "/stat");
    if (!statFile.is_open()) {
        int error = errno;
        LOG_WARN("Open disk statistics failed, diskPath:" << diskPath << ", sysPath:" << sysPath << ", errno:" << error
                                                          << ", error:" << std::strerror(error) << ".");
        return {};
    }

    uint64_t readsCompleted = 0;
    uint64_t readsMerged = 0;
    uint64_t readMilliseconds = 0;
    uint64_t writesCompleted = 0;
    uint64_t writesMerged = 0;
    DiskIoSnapshot result;
    statFile >> readsCompleted >> readsMerged >> result.sectorsRead >> readMilliseconds >> writesCompleted >>
        writesMerged >> result.sectorsWritten;
    result.valid = !statFile.fail();
    if (!result.valid) {
        LOG_WARN("Parse disk statistics failed, diskPath:"
                 << diskPath << ", sysPath:" << sysPath
                 << ", expectedFields:7, streamState:" << static_cast<uint32_t>(statFile.rdstate())
                 << ", eof:" << statFile.eof() << ", fail:" << statFile.fail() << ", bad:" << statFile.bad() << ".");
    }
    return result;
}

uint64_t CalculateBandwidth(uint64_t before, uint64_t after, uint64_t elapsedNanoseconds)
{
    if (after < before || elapsedNanoseconds == 0) {
        return 0;
    }
    long double bytes = static_cast<long double>(after - before) * SECTOR_SIZE_BYTES;
    long double bytesPerSecond = bytes * 1000000000.0L / elapsedNanoseconds;
    return static_cast<uint64_t>(bytesPerSecond);
}

} // namespace

namespace ock {
namespace bio {

void DiskResourceMonitor::FillHealth(const UbsioDiskAlarmSnapshot &snapshot, DiskResourcesDesc *disks, uint16_t diskNum)
{
    constexpr uint8_t statuses[] = {UBSIO_DISK_HEALTH_INITIALIZING, UBSIO_DISK_HEALTH_OK,
                                    UBSIO_DISK_HEALTH_STALE,        UBSIO_DISK_HEALTH_UNAVAILABLE,
                                    UBSIO_DISK_HEALTH_UNSUPPORTED,  UBSIO_DISK_HEALTH_PERMISSION_DENIED};
    constexpr std::pair<UbsioDiskAlarmRule, uint8_t> flags[] = {
        {UBSIO_ALARM_ENDURANCE, UBSIO_DISK_ALARM_ENDURANCE_WARNING},
        {UBSIO_ALARM_REPLACE, UBSIO_DISK_ALARM_ENDURANCE_EXHAUSTED},
        {UBSIO_ALARM_MEDIA, UBSIO_DISK_ALARM_MEDIA_ERRORS},
        {UBSIO_ALARM_COLLECTION, UBSIO_DISK_ALARM_COLLECTION_FAILURE}};
    const auto end = snapshot.paths + snapshot.pathCount;
    for (uint16_t i = 0; i < diskNum; ++i) {
        auto &resource = disks[i];
        const auto path = std::find_if(snapshot.paths, end, [&resource](const UbsioDiskAlarmPath &entry) {
            return std::strcmp(entry.path, resource.path) == 0;
        });
        if (path == end) {
            resource.health = {};
            resource.health.sampleStatus = UBSIO_DISK_HEALTH_ABSENT;
            continue;
        }
        const auto &disk = snapshot.devices[path->deviceIndex];
        const auto failures = static_cast<uint8_t>(std::min<uint32_t>(disk.failures, UINT8_MAX));
        auto &health = resource.health;
        health = {statuses[disk.status],
                  disk.percentageUsed,
                  disk.availableSpare,
                  disk.spareThreshold,
                  disk.criticalWarning,
                  0,
                  failures};
        for (const auto &flag : flags) {
            if (disk.alarms[flag.first].since != 0) {
                health.alarmFlags |= flag.second;
            }
        }
        if (disk.lastSuccess != 0 &&
            ((disk.criticalWarning & UBSIO_ALARM_SPARE_LOW_BIT) != 0 || disk.availableSpare < disk.spareThreshold)) {
            health.alarmFlags |= UBSIO_DISK_ALARM_SPARE_LOW;
        }
    }
}

void DiskResourceMonitor::Query(DiskResourcesDesc *disks, uint16_t &diskNum)
{
    diskNum = 0;
    if (disks == nullptr) {
        return;
    }

    const auto &diskPaths = BioConfig::Instance()->GetDaemonConfig().diskList;
    diskNum = static_cast<uint16_t>(std::min<size_t>(diskPaths.size(), DISK_RESOURCE_MAX_NUM));
    if (diskNum == 0) {
        return;
    }

    std::vector<std::string> bandwidthSysPaths(diskNum);
    std::vector<bool> bandwidthSysPathValid(diskNum, false);
    std::vector<DiskIoSnapshot> before(diskNum);
    bool hasValidSnapshot = false;
    for (uint16_t index = 0; index < diskNum; ++index) {
        disks[index] = {};
        disks[index].health.sampleStatus = UBSIO_DISK_HEALTH_ABSENT;
        disks[index].diskId = index;
        disks[index].status = static_cast<uint16_t>(BdmGetDiskStatus(index));
        std::snprintf(disks[index].path, sizeof(disks[index].path), "%s", diskPaths[index].c_str());
        bandwidthSysPathValid[index] = GetBandwidthSysPath(diskPaths[index], bandwidthSysPaths[index]);
        if (bandwidthSysPathValid[index]) {
            before[index] = ReadDiskIoSnapshot(diskPaths[index], bandwidthSysPaths[index]);
            hasValidSnapshot = hasValidSnapshot || before[index].valid;
        }
    }

    auto sampleStart = std::chrono::steady_clock::now();
    if (hasValidSnapshot) {
        std::this_thread::sleep_for(std::chrono::milliseconds(BANDWIDTH_SAMPLE_INTERVAL_MS));
    }
    auto sampleEnd = std::chrono::steady_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(sampleEnd - sampleStart).count();

    for (uint16_t index = 0; index < diskNum; ++index) {
        if (before[index].valid) {
            auto after = ReadDiskIoSnapshot(diskPaths[index], bandwidthSysPaths[index]);
            if (after.valid) {
                if (elapsed <= 0 || after.sectorsRead < before[index].sectorsRead ||
                    after.sectorsWritten < before[index].sectorsWritten) {
                    LOG_WARN("Invalid disk statistics delta, diskPath:"
                             << diskPaths[index] << ", elapsedNanoseconds:" << elapsed << ", beforeReadSectors:"
                             << before[index].sectorsRead << ", afterReadSectors:" << after.sectorsRead
                             << ", beforeWriteSectors:" << before[index].sectorsWritten
                             << ", afterWriteSectors:" << after.sectorsWritten << ".");
                } else {
                    disks[index].readBandwidth = CalculateBandwidth(before[index].sectorsRead, after.sectorsRead,
                                                                    static_cast<uint64_t>(elapsed));
                    disks[index].writeBandwidth = CalculateBandwidth(before[index].sectorsWritten, after.sectorsWritten,
                                                                     static_cast<uint64_t>(elapsed));
                    disks[index].totalBandwidth = disks[index].readBandwidth + disks[index].writeBandwidth;
                    disks[index].bandwidthValid = 1;
                }
            }
        }
    }
}

} // namespace bio
} // namespace ock

namespace {
constexpr auto ALARM_SAMPLE_INTERVAL = std::chrono::minutes(5);
constexpr uint8_t NVME_ADMIN_GET_LOG_PAGE = 0x02;
constexpr uint32_t NVME_SMART_LOG_PAGE_ID = 0x02;
constexpr uint32_t NVME_LOG_RETAIN_ASYNC_EVENTS = 1U << 15U;
constexpr uint32_t NVME_LOG_DWORD_COUNT_SHIFT = 16U;
constexpr size_t SMART_LOG_SIZE = 512;
constexpr size_t SMART_CRITICAL_WARNING_OFFSET = 0;
constexpr size_t SMART_AVAILABLE_SPARE_OFFSET = 3;
constexpr size_t SMART_SPARE_THRESHOLD_OFFSET = 4;
constexpr size_t SMART_PERCENTAGE_USED_OFFSET = 5;
constexpr size_t SMART_DATA_WRITTEN_OFFSET = 48;
constexpr size_t SMART_MEDIA_ERRORS_OFFSET = 160;

struct AlarmTarget {
    std::string controller;
    std::string serial;
    dev_t node = 0;
    int32_t error = 0;

    bool operator==(const AlarmTarget &other) const
    {
        return controller == other.controller && serial == other.serial && node == other.node && error == other.error;
    }
};

int32_t ResolveMultipathDisk(std::string &disk)
{
    // Linux exposes the controller paths of nvme0n1 as nvme0c<N>n1 under /sys/block.
    const auto name = disk.substr(disk.find_last_of('/') + 1);
    const auto ns = name.find('n', 4);
    if (ns == std::string::npos) {
        return -EOPNOTSUPP;
    }
    const auto prefix = name.substr(0, ns) + 'c';
    const auto suffix = name.substr(ns);
    std::unique_ptr<DIR, int (*)(DIR *)> dir(opendir("/sys/block"), closedir);
    if (!dir) {
        return -errno;
    }
    std::string match;
    errno = 0;
    while (const auto *entry = readdir(dir.get())) {
        if (std::strncmp(entry->d_name, prefix.c_str(), prefix.size()) != 0) {
            continue;
        }
        const auto *id = entry->d_name + prefix.size();
        const auto digits = std::strspn(id, "0123456789");
        if (digits == 0 || suffix != id + digits) {
            continue;
        }
        if (!match.empty()) {
            return -EOPNOTSUPP;
        }
        match = entry->d_name;
    }
    if (errno != 0 || match.empty()) {
        return -ENODEV;
    }
    disk = "/sys/block/" + match;
    return ock::bio::FileUtil::CanonicalPath(disk) ? 0 : -ENODEV;
}

int32_t ResolveAlarmTarget(const std::string &path, AlarmTarget &target)
{
    using ock::bio::FileUtil;
    struct stat info {
    };
    if (stat(path.c_str(), &info) != 0) {
        return -errno;
    }
    if (!S_ISBLK(info.st_mode)) {
        return -EOPNOTSUPP;
    }
    std::string disk;
    errno = 0;
    if (!FileUtil::GetPhysicalDiskKey(path, disk)) {
        return errno != 0 ? -errno : -ENODEV;
    }
    if (disk.compare(0, 15, "/sys/dev/block/") == 0) {
        return -ENODEV;
    }
    if (disk.find("/sys/devices/virtual/nvme-subsystem/") == 0) {
        const auto ret = ResolveMultipathDisk(disk);
        if (ret != 0) {
            return ret;
        }
    }
    if (disk.compare(0, 13, "/sys/devices/") != 0 || disk.compare(0, 21, "/sys/devices/virtual/") == 0) {
        return -EOPNOTSUPP;
    }
    const auto controller = disk.substr(0, disk.find_last_of('/'));
    const auto name = controller.substr(controller.find_last_of('/') + 1);
    if (name.size() <= 4 || name.compare(0, 4, "nvme") != 0 ||
        name.find_first_not_of("0123456789", 4) != std::string::npos) {
        return -EOPNOTSUPP;
    }
    std::string nvmeClassPath = "/sys/class/nvme/" + name;
    if (!FileUtil::CanonicalPath(nvmeClassPath)) {
        return -ENODEV;
    }
    if (nvmeClassPath != controller) {
        return -EOPNOTSUPP;
    }
    std::string transport;
    if (!(std::ifstream(controller + "/transport") >> transport)) {
        return -ENODEV;
    }
    if (transport != "pcie") {
        return -EOPNOTSUPP;
    }
    unsigned int majorId = 0;
    unsigned int minorId = 0;
    char delimiter = '\0';
    std::ifstream serialFile(controller + "/serial");
    std::ifstream nodeFile(controller + "/dev");
    if (!std::getline(serialFile, target.serial) || !(nodeFile >> majorId >> delimiter >> minorId) ||
        delimiter != ':') {
        return -ENODEV;
    }
    const auto last = target.serial.find_last_not_of(" \t\r");
    if (last == std::string::npos || last >= sizeof(UbsioDiskAlarmDevice{}.serial) - 1) {
        return -ENODEV;
    }
    target.serial.resize(last + 1);
    target.controller = "/dev/" + name;
    target.node = makedev(majorId, minorId);
    return 0;
}

std::vector<AlarmTarget> ResolveAlarmTargets(const std::vector<std::string> &paths)
{
    std::vector<AlarmTarget> targets(paths.size());
    for (size_t i = 0; i < paths.size(); ++i) {
        targets[i].error = ResolveAlarmTarget(paths[i], targets[i]);
    }
    return targets;
}

int32_t ReadSmartLog(const AlarmTarget &target, uint8_t (&log)[SMART_LOG_SIZE])
{
    int fd = open(target.controller.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -errno;
    }
    struct stat info {
    };
    int32_t ret = 0;
    if (fstat(fd, &info) != 0) {
        ret = -errno;
    } else if (!S_ISCHR(info.st_mode) || info.st_rdev != target.node) {
        ret = -ENODEV;
    } else {
        nvme_admin_cmd cmd{};
        cmd.opcode = NVME_ADMIN_GET_LOG_PAGE;
        cmd.nsid = UINT32_MAX;
        cmd.addr = reinterpret_cast<uintptr_t>(log);
        cmd.data_len = sizeof(log);
        cmd.cdw10 = ((sizeof(log) / sizeof(uint32_t) - 1) << NVME_LOG_DWORD_COUNT_SHIFT) |
                    NVME_LOG_RETAIN_ASYNC_EVENTS | NVME_SMART_LOG_PAGE_ID;
        // Leave timeout_ms at zero to use the kernel's configured admin queue timeout.
        ret = ioctl(fd, NVME_IOCTL_ADMIN_CMD, &cmd);
        if (ret < 0) {
            ret = -errno;
        }
    }
    close(fd);
    return ret;
}

using SmartCount = __uint128_t;

SmartCount ReadCounter(const uint8_t *bytes)
{
    SmartCount value = 0;
    for (size_t i = sizeof(value); i > 0; --i) {
        value = (value << 8U) | bytes[i - 1];
    }
    return value;
}

SmartCount UnpackCounter(UbsioSmartCounter value)
{
    return (static_cast<SmartCount>(value.high) << 64U) | value.low;
}

UbsioSmartCounter PackCounter(SmartCount value)
{
    return {static_cast<uint64_t>(value), static_cast<uint64_t>(value >> 64U)};
}

void SetAlarm(UbsioDiskAlarmTime &alarm, bool active, uint64_t now)
{
    if (!active) {
        alarm = {};
        return;
    }
    if (alarm.since == 0) {
        alarm.since = now;
    }
    alarm.confirmed = now;
}

void UpdateMediaAlarm(UbsioDiskAlarmDevice &disk, uint32_t &quietSamples, SmartCount current, uint64_t now)
{
    const auto previous = UnpackCounter(disk.mediaErrors);
    auto &alarm = disk.alarms[UBSIO_ALARM_MEDIA];
    if (disk.lastSuccess == 0 || current < previous) {
        quietSamples = 0;
        alarm = {};
        disk.mediaBefore = {};
        disk.mediaAfter = {};
        disk.mediaDelta = {};
    } else if (current > previous) {
        disk.mediaBefore = disk.mediaErrors;
        disk.mediaAfter = PackCounter(current);
        disk.mediaDelta = PackCounter(current - previous);
        quietSamples = 0;
        SetAlarm(alarm, true, now);
    } else if (alarm.since != 0) {
        SetAlarm(alarm, ++quietSamples < UBSIO_ALARM_CONFIRM_SAMPLES, now);
    }
    disk.mediaErrors = PackCounter(current);
}

uint32_t FindPreviousDiskIndex(const UbsioDiskAlarmSnapshot &previous, const std::string &path,
                               const AlarmTarget &target)
{
    if (target.error == -EOPNOTSUPP) {
        return previous.deviceCount;
    }
    if (target.error == 0) {
        for (uint32_t i = 0; i < previous.deviceCount; ++i) {
            const auto &disk = previous.devices[i];
            if (target.controller == disk.controller && target.serial == disk.serial) {
                return i;
            }
        }
        return previous.deviceCount;
    }
    for (uint32_t i = 0; i < previous.pathCount; ++i) {
        if (path == previous.paths[i].path) {
            return previous.paths[i].deviceIndex;
        }
    }
    return previous.deviceCount;
}

struct AlarmGroup {
    AlarmTarget reader;
    std::vector<size_t> paths;
    UbsioDiskAlarmDevice disk{};
    ock::bio::DiskAlarmCounters counters;
    uint32_t deviceIndex = UINT32_MAX;
};

std::vector<AlarmGroup> GroupAlarmTargets(
    const std::vector<std::string> &paths, const std::vector<AlarmTarget> &targets,
    const UbsioDiskAlarmSnapshot &previous,
    const std::array<ock::bio::DiskAlarmCounters, UBSIO_ALARM_MAX_DISKS> &previousCounters)
{
    std::map<std::pair<std::string, std::string>, size_t> indices;
    std::vector<AlarmGroup> groups;
    for (size_t i = 0; i < paths.size(); ++i) {
        const auto &target = targets[i];
        const auto oldIndex = FindPreviousDiskIndex(previous, paths[i], target);
        const auto *old = oldIndex < previous.deviceCount ? &previous.devices[oldIndex] : nullptr;
        const std::string controller = target.error == 0 ? target.controller : (old ? old->controller : "");
        const std::string serial = target.error == 0 ? target.serial : (old ? old->serial : "");
        auto entry = indices.emplace(std::make_pair(controller, controller.empty() ? paths[i] : serial), groups.size());
        if (entry.second) {
            groups.emplace_back();
            auto &group = groups.back();
            if (old != nullptr) {
                group.disk = *old;
                group.counters = previousCounters[oldIndex];
            }
            std::snprintf(group.disk.controller, sizeof(group.disk.controller), "%s", controller.c_str());
            std::snprintf(group.disk.serial, sizeof(group.disk.serial), "%s", serial.c_str());
        }
        auto &group = groups[entry.first->second];
        if (entry.second || target.error == 0) {
            group.reader = target;
        }
        group.paths.push_back(i);
    }
    return groups;
}

void ReadAlarmGroup(AlarmGroup &group, const std::vector<std::string> &paths, const std::vector<AlarmTarget> &targets,
                    std::map<std::string, AlarmGroup *> &verified)
{
    const auto &reader = group.reader;
    const auto now = static_cast<uint64_t>(std::time(nullptr));
    if (reader.error == -EOPNOTSUPP) {
        group.disk.status = UBSIO_DISK_UNSUPPORTED;
        group.disk.attempted = now;
        group.disk.error = reader.error;
    } else {
        uint8_t log[SMART_LOG_SIZE]{};
        const auto error = reader.error == 0 ? ReadSmartLog(reader, log) : reader.error;
        ock::bio::DiskResourceMonitor::UpdateAlarm(group.disk, group.counters, log, error, now);
    }
    for (const auto i : group.paths) {
        AlarmTarget after;
        after.error = ResolveAlarmTarget(paths[i], after);
        if (after == targets[i] && (reader.error != 0 || after == reader)) {
            verified.emplace(paths[i], &group);
        }
    }
}

bool AllSmartReadsDenied(const std::vector<AlarmGroup> &groups)
{
    return !groups.empty() && std::all_of(groups.begin(), groups.end(), [](const AlarmGroup &group) {
        const auto error = group.disk.error;
        return group.reader.error == 0 && (error == -EACCES || error == -EPERM);
    });
}
} // namespace

namespace ock {
namespace bio {

void DiskResourceMonitor::UpdateAlarm(UbsioDiskAlarmDevice &disk, DiskAlarmCounters &counters, const uint8_t *log,
                                      int32_t error, uint64_t now)
{
    disk.attempted = now;
    disk.error = error;
    if (error != 0) {
        disk.status = disk.lastSuccess != 0 ? UBSIO_DISK_STALE : UBSIO_DISK_UNAVAILABLE;
        counters = {};
        if (disk.failures != UINT32_MAX) {
            ++disk.failures;
        }
        SetAlarm(disk.alarms[UBSIO_ALARM_COLLECTION], disk.failures >= UBSIO_ALARM_FAILURE_LIMIT, now);
        return;
    }

    UpdateMediaAlarm(disk, counters.mediaQuietSamples, ReadCounter(log + SMART_MEDIA_ERRORS_OFFSET), now);
    disk.lastSuccess = now;
    disk.status = UBSIO_DISK_OK;
    disk.failures = 0;
    disk.criticalWarning = log[SMART_CRITICAL_WARNING_OFFSET];
    disk.availableSpare = log[SMART_AVAILABLE_SPARE_OFFSET];
    disk.spareThreshold = log[SMART_SPARE_THRESHOLD_OFFSET];
    disk.percentageUsed = log[SMART_PERCENTAGE_USED_OFFSET];
    disk.dataUnitsWritten = PackCounter(ReadCounter(log + SMART_DATA_WRITTEN_OFFSET));
    const bool replace = disk.percentageUsed >= UBSIO_ALARM_CRITICAL_USED;
    if (disk.percentageUsed < UBSIO_ALARM_WARN_USED || replace) {
        counters.enduranceSamples = 0;
        disk.enduranceConfirmedSamples = 0;
    } else if (disk.enduranceConfirmedSamples == 0) {
        ++counters.enduranceSamples;
        if (counters.enduranceSamples >= UBSIO_ALARM_CONFIRM_SAMPLES) {
            disk.enduranceConfirmedSamples = counters.enduranceSamples;
        }
    }
    SetAlarm(disk.alarms[UBSIO_ALARM_ENDURANCE], disk.enduranceConfirmedSamples != 0, now);
    SetAlarm(disk.alarms[UBSIO_ALARM_REPLACE], replace, now);
    SetAlarm(disk.alarms[UBSIO_ALARM_HEALTH],
             (disk.criticalWarning & UBSIO_ALARM_HEALTH_BITS) != 0 || disk.availableSpare < disk.spareThreshold, now);
    SetAlarm(disk.alarms[UBSIO_ALARM_TEMPERATURE], (disk.criticalWarning & UBSIO_ALARM_TEMP_BIT) != 0, now);
    SetAlarm(disk.alarms[UBSIO_ALARM_COLLECTION], false, now);
}

DiskResourceMonitor::~DiskResourceMonitor()
{
    StopAlarm();
}

int32_t DiskResourceMonitor::StartAlarm(bool hasDiskCache, const std::vector<std::string> &paths,
                                        std::mutex &pathsMutex, uint32_t slot)
try {
    std::lock_guard<std::mutex> pathsLock(pathsMutex);
    std::lock_guard<std::mutex> lock(mAlarmMutex);
    auto initial = std::make_shared<UbsioDiskAlarmSnapshot>();
    initial->pid = static_cast<uint32_t>(getpid());
    initial->slot = slot;
    if (!hasDiskCache) {
        mAlarmSnapshot = std::move(initial);
        return 0;
    }
    initial->deviceCount = initial->pathCount = std::min<size_t>(paths.size(), UBSIO_ALARM_MAX_DISKS);
    for (uint32_t i = 0; i < initial->pathCount; ++i) {
        auto &part = initial->paths[i];
        part.deviceIndex = i;
        std::snprintf(part.path, sizeof(part.path), "%s", paths[i].c_str());
    }
    mAlarmStopping = false;
    int32_t startError = 0;
    try {
        mAlarmThread = std::thread(&DiskResourceMonitor::PollAlarm, this, std::cref(paths), std::ref(pathsMutex));
    } catch (const std::system_error &error) {
        startError = -error.code().value();
        for (uint32_t i = 0; i < initial->deviceCount; ++i) {
            DiskAlarmCounters counters{};
            UpdateAlarm(initial->devices[i], counters, nullptr, startError, static_cast<uint64_t>(std::time(nullptr)));
        }
    }
    mAlarmSnapshot = std::move(initial);
    return startError;
} catch (const std::bad_alloc &) {
    return -ENOMEM;
}

void DiskResourceMonitor::StopAlarm()
{
    {
        std::lock_guard<std::mutex> lock(mAlarmMutex);
        mAlarmStopping = true;
    }
    mAlarmWake.notify_all();
    if (mAlarmThread.joinable()) {
        mAlarmThread.join();
    }
    std::lock_guard<std::mutex> lock(mAlarmMutex);
    mAlarmSnapshot.reset();
}

std::shared_ptr<const UbsioDiskAlarmSnapshot> DiskResourceMonitor::GetAlarmSnapshot() const
{
    std::lock_guard<std::mutex> lock(mAlarmMutex);
    return mAlarmSnapshot;
}

void DiskResourceMonitor::SampleAlarm(const std::vector<std::string> &paths, std::mutex &pathsMutex,
                                      AlarmCounters &counters)
{
    const auto previous = GetAlarmSnapshot();
    std::vector<std::string> current;
    {
        std::lock_guard<std::mutex> lock(pathsMutex);
        current.assign(paths.begin(), paths.begin() + std::min<size_t>(paths.size(), UBSIO_ALARM_MAX_DISKS));
    }
    const auto targets = ResolveAlarmTargets(current);
    auto groups = GroupAlarmTargets(current, targets, *previous, counters);
    std::map<std::string, AlarmGroup *> verified;
    for (auto &group : groups) {
        if (mAlarmStopping) {
            return;
        }
        ReadAlarmGroup(group, current, targets, verified);
    }
    auto next = std::make_shared<UbsioDiskAlarmSnapshot>();
    AlarmCounters nextCounters{};
    next->generation = previous->generation + 1;
    next->pid = previous->pid;
    next->slot = previous->slot;
    std::unique_lock<std::mutex> pathsLock(pathsMutex);
    // Only a complete, stable initial sample can disable polling for this instance.
    const bool permissionDenied = previous->generation == 0 && paths == current && verified.size() == current.size() &&
                                  AllSmartReadsDenied(groups);
    for (size_t i = 0; i < std::min<size_t>(paths.size(), UBSIO_ALARM_MAX_DISKS); ++i) {
        auto found = verified.find(paths[i]);
        if (found == verified.end()) {
            continue;
        }
        auto &group = *found->second;
        if (group.deviceIndex == UINT32_MAX) {
            group.deviceIndex = next->deviceCount++;
            next->devices[group.deviceIndex] = group.disk;
            if (permissionDenied) {
                next->devices[group.deviceIndex].status = UBSIO_DISK_PERMISSION_DENIED;
            }
            nextCounters[group.deviceIndex] = group.counters;
        }
        auto &path = next->paths[next->pathCount++];
        path.deviceIndex = group.deviceIndex;
        std::snprintf(path.path, sizeof(path.path), "%s", paths[i].c_str());
    }
    {
        std::lock_guard<std::mutex> lock(mAlarmMutex);
        if (mAlarmStopping) {
            return;
        }
        mAlarmSnapshot = std::move(next);
        counters = nextCounters;
        mAlarmStopping = permissionDenied;
    }
    if (permissionDenied) {
        pathsLock.unlock();
        LOG_WARN("Disk SMART sampling disabled: reason=permission, first_error="
                 << groups.front().disk.error
                 << ". All controllers denied the initial read. Check controller access and NVME_IOCTL_ADMIN_CMD "
                    "permissions, then restart the UBS IO process.");
    }
}

void DiskResourceMonitor::PollAlarm(const std::vector<std::string> &paths, std::mutex &pathsMutex)
{
    AlarmCounters counters{};
    while (!mAlarmStopping) {
        try {
            SampleAlarm(paths, pathsMutex, counters);
        } catch (const std::exception &error) {
            try {
                LOG_WARN("Disk SMART sampling failed: " << error.what());
            } catch (const std::bad_alloc &) {
                // The logger may also run out of memory while formatting the warning.
                std::fprintf(stderr, "Disk SMART sampling failed: %s\n", error.what());
            }
        }
        std::unique_lock<std::mutex> lock(mAlarmMutex);
        mAlarmWake.wait_for(lock, ALARM_SAMPLE_INTERVAL, [this] { return mAlarmStopping.load(); });
    }
}
} // namespace bio
} // namespace ock
