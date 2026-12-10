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

#ifndef HDAGGER_DAGGER_FILE_H
#define HDAGGER_DAGGER_FILE_H

#include <bio_log.h>
#include <bio_str_util.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace ock {
namespace bio {
class FileUtil {
public:
    /*
     * @brief Check if file or dir exists
     */
    static bool Exist(const std::string &path);

    /*
     * @brief Check if the file or dir readable
     */
    static bool Readable(const std::string &path);

    /*
     * @brief Check if the file or dir writable
     */
    static bool Writable(const std::string &path);

    /*
     * @brief Check if the file or dir readable and writable
     */
    static bool ReadAndWritable(const std::string &path);

    /*
     * @brief Check if path is an absolute regular file
     */
    static bool IsAbsoluteRegularFile(const std::string &path);

    /*
     * @brief Join directory and child name
     */
    static std::string JoinPath(const std::string &directory, const std::string &name);

    /*
     * @brief Create dir
     */
    static bool MakeDir(const std::string &path, uint32_t mode);

    /*
     * @brief Create dir recursively if parent doesn't exist
     */
    static bool MakeDirRecursive(const std::string &path, uint32_t mode);

    /*
     * @brief Create directory recursively and replace path with its canonical path
     */
    static bool PrepareDirectory(std::string &path, uint32_t mode);

    /*
     * @brief Remove the dir without sub dirs
     */
    static bool Remove(const std::string &path, bool canonicalPath = true);

    /*
     * @brief Remove the dir recursively, its sub dir will be removed
     */
    static bool RemoveDirRecursive(const std::string &path);

    /*
     * @brief Get the realpath for security consideration
     */
    static bool CanonicalPath(std::string &path);

    static int64_t GetDiskCapacity(std::string &diskPath);

    static bool GetBlockDeviceSysPath(const std::string &diskPath, std::string &diskSysPath);

    static bool GetPhysicalDiskKey(const std::string &diskPath, std::string &diskKey);

    static int64_t GetDiskCapacityWithDiagnostics(std::string &diskPath, std::string &failedOperation,
                                                  int32_t &errorCode);

    static bool CheckNoPartitions(const std::string &sysDevPath, std::string &reason);

    static bool CheckNotMounted(const std::string &mountInfoPath, const std::string &deviceNumber, std::string &reason);

    static bool ValidateRawDisk(const std::string &diskPath, std::string &reason);

    static bool AppendConfigToLine(std::vector<std::string> &lines, const std::string &key,
                                   const std::string &newConfig);

    static bool ParseConfigLine(const std::string &line, std::string &key, std::string &value);

    static int64_t FindTargetLine(const std::vector<std::string> &lines, const std::string &key);

    static bool WriteFile(const std::string &filename, const std::vector<std::string> &lines);

    static bool ReadFile(const std::string &filename, std::vector<std::string> &lines);

    static bool BackUpFile(const std::string &srcPath, const std::string &destPath);

    static bool RenameFile(const std::string &oldPath, const std::string &newPath);

    static bool RemoveFile(const std::string &filePath);

    /*
     * @brief fsync a regular file to make its content durable
     */
    static bool SyncFile(const std::string &filePath);

    /*
     * @brief fsync a directory to make name operations (create/rename/remove) durable
     */
    static bool SyncDir(const std::string &dirPath);
};

inline bool FileUtil::Exist(const std::string &path)
{
    return access(reinterpret_cast<const char *>(path.c_str()), 0) != -1;
}

inline bool FileUtil::Readable(const std::string &path)
{
    return access(reinterpret_cast<const char *>(path.c_str()), F_OK | R_OK) != -1;
}

inline bool FileUtil::Writable(const std::string &path)
{
    return access(reinterpret_cast<const char *>(path.c_str()), F_OK | W_OK) != -1;
}

inline bool FileUtil::ReadAndWritable(const std::string &path)
{
    return access(reinterpret_cast<const char *>(path.c_str()), F_OK | R_OK | W_OK) != -1;
}

inline bool FileUtil::IsAbsoluteRegularFile(const std::string &path)
{
    if (path.empty() || path.front() != '/') {
        return false;
    }

    struct stat pathStat {
    };
    return stat(path.c_str(), &pathStat) == 0 && S_ISREG(pathStat.st_mode);
}

inline std::string FileUtil::JoinPath(const std::string &directory, const std::string &name)
{
    if (directory.empty() || directory.back() == '/') {
        return directory + name;
    }
    return directory + "/" + name;
}

inline bool FileUtil::MakeDir(const std::string &path, uint32_t mode)
{
    if (path.empty()) {
        return false;
    }

    if (Exist(path)) {
        return true;
    }

    return ::mkdir(path.c_str(), mode) == 0;
}

inline bool FileUtil::MakeDirRecursive(const std::string &path, uint32_t mode)
{
    if (path.empty()) {
        return false;
    }

    std::string dirPath = path;
    while (dirPath.size() > 1 && dirPath.back() == '/') {
        dirPath.pop_back();
    }

    if (Exist(dirPath)) {
        return true;
    }

    char *chPath = const_cast<char *>(dirPath.c_str());
    char *p = strchr(chPath + 1, '/');
    for (; p != nullptr; (p = strchr(p + 1, '/'))) {
        *p = '\0';
        if (mkdir(chPath, mode) == -1) {
            if (errno != EEXIST) {
                *p = '/';
                return false;
            }
        }
        *p = '/';
    }

    return ::mkdir(chPath, mode) == 0 || errno == EEXIST;
}

inline bool FileUtil::PrepareDirectory(std::string &path, uint32_t mode)
{
    if (!MakeDirRecursive(path, mode) || !CanonicalPath(path)) {
        return false;
    }

    struct stat pathStat {
    };
    return stat(path.c_str(), &pathStat) == 0 && S_ISDIR(pathStat.st_mode);
}

inline bool FileUtil::Remove(const std::string &path, bool canonicalPath)
{
    if (path.empty() || path.size() > 4096L) {
        return false;
    }

    std::string realPath = path;
    if (canonicalPath && !CanonicalPath(realPath)) {
        return false;
    }

    return ::remove(realPath.c_str()) == 0;
}

inline bool FileUtil::RemoveDirRecursive(const std::string &path)
{
    if (path.empty() || path.size() > 4096L) {
        return false;
    }

    std::string realPath = path;
    if (!CanonicalPath(realPath)) {
        return false;
    }

    DIR *dir = opendir(realPath.c_str());
    if (dir == nullptr) {
        return false;
    }

    struct dirent *entry = nullptr;
    while ((entry = readdir(dir))) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        struct stat statBuf {
        };
        std::string absPath = realPath + "/" + entry->d_name;
        if (!stat(absPath.c_str(), &statBuf) && S_ISDIR(statBuf.st_mode)) {
            RemoveDirRecursive(absPath);
        }

        ::remove(absPath.c_str());
    }

    ::closedir(dir);

    ::remove(realPath.c_str());
    return true;
}

inline bool FileUtil::CanonicalPath(std::string &path)
{
    if (path.empty() || path.size() > 4096L) {
        return false;
    }

    /* It will allocate memory to store path */
    char *realPath = realpath(path.c_str(), nullptr);
    if (realPath == nullptr) {
        return false;
    }

    path = realPath;
    free(realPath);
    return true;
}

inline int64_t FileUtil::GetDiskCapacity(std::string &diskPath)
{
    std::string failedOperation;
    int32_t errorCode = 0;
    return GetDiskCapacityWithDiagnostics(diskPath, failedOperation, errorCode);
}

inline int64_t FileUtil::GetDiskCapacityWithDiagnostics(std::string &diskPath, std::string &failedOperation,
                                                        int32_t &errorCode)
{
    failedOperation.clear();
    errorCode = 0;
    char canonicalPath[PATH_MAX] = {};
    if (realpath(diskPath.c_str(), canonicalPath) == nullptr) {
        errorCode = errno;
        failedOperation = "realpath";
        return 0;
    }
    // get the capacity of this device
    int fd = open(canonicalPath, (O_RDWR | O_SYNC));
    int32_t openError = errno;
    if (fd < 0) {
        errorCode = openError;
        failedOperation = "open(O_RDWR|O_SYNC)";
        return 0;
    }
    off_t off = lseek(fd, 0, SEEK_END);
    if (off < 0) {
        errorCode = errno;
        failedOperation = "lseek(SEEK_END)";
        close(fd);
        return 0;
    }
    close(fd);
    return off;
}

inline bool FileUtil::GetBlockDeviceSysPath(const std::string &diskPath, std::string &diskSysPath)
{
    std::string realDiskPath = diskPath;
    if (!CanonicalPath(realDiskPath)) {
        return false;
    }

    struct stat statBuf {
    };
    if (stat(realDiskPath.c_str(), &statBuf) != 0) {
        return false;
    }

    if (!S_ISBLK(statBuf.st_mode)) {
        diskSysPath = realDiskPath;
        return true;
    }

    std::string sysDevPath =
        "/sys/dev/block/" + std::to_string(major(statBuf.st_rdev)) + ":" + std::to_string(minor(statBuf.st_rdev));
    char realSysDevPath[PATH_MAX] = {};
    if (realpath(sysDevPath.c_str(), realSysDevPath) == nullptr) {
        diskSysPath = sysDevPath;
        return true;
    }

    diskSysPath = realSysDevPath;
    return true;
}

inline bool FileUtil::GetPhysicalDiskKey(const std::string &diskPath, std::string &diskKey)
{
    std::string diskSysPath;
    if (!GetBlockDeviceSysPath(diskPath, diskSysPath)) {
        return false;
    }

    if (diskSysPath.compare(0, 5, "/sys/") != 0) {
        diskKey = diskSysPath;
        return true;
    }

    while (Exist(diskSysPath + "/partition")) {
        auto pos = diskSysPath.find_last_of('/');
        if (pos == std::string::npos) {
            break;
        }
        diskSysPath = diskSysPath.substr(0, pos);
    }

    diskKey = diskSysPath;
    return true;
}

inline bool FileUtil::CheckNoPartitions(const std::string &sysDevPath, std::string &reason)
{
    DIR *dir = opendir(sysDevPath.c_str());
    if (dir == nullptr) {
        reason = "failed to inspect device partitions";
        return false;
    }

    errno = 0;
    struct dirent *entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        std::string childPath = sysDevPath + "/" + entry->d_name;
        if (Exist(childPath + "/partition")) {
            reason = "the configured device contains partition " + std::string(entry->d_name);
            closedir(dir);
            return false;
        }
        errno = 0;
    }
    if (errno != 0) {
        reason = "failed to enumerate device partitions";
        closedir(dir);
        return false;
    }

    closedir(dir);
    return true;
}

inline bool FileUtil::CheckNotMounted(const std::string &mountInfoPath, const std::string &deviceNumber,
                                      std::string &reason)
{
    std::ifstream mountInfo(mountInfoPath);
    if (!mountInfo.is_open()) {
        reason = "failed to inspect mounted devices";
        return false;
    }

    bool parsed = false;
    std::string line;
    while (std::getline(mountInfo, line)) {
        std::istringstream lineStream(line);
        std::string mountId;
        std::string parentId;
        std::string mountedDevice;
        if (!(lineStream >> mountId >> parentId >> mountedDevice)) {
            continue;
        }
        parsed = true;
        if (mountedDevice == deviceNumber) {
            reason = "the configured device is mounted";
            return false;
        }
    }

    if (!parsed) {
        reason = "failed to parse mounted devices";
        return false;
    }
    return true;
}

inline bool FileUtil::ValidateRawDisk(const std::string &diskPath, std::string &reason)
{
    reason.clear();
    struct stat statBuf {
    };
    if (stat(diskPath.c_str(), &statBuf) != 0) {
        reason = "failed to get device status";
        return false;
    }
    if (!S_ISBLK(statBuf.st_mode)) {
        reason = "the configured path is not a block device";
        return false;
    }

    std::string deviceNumber = std::to_string(major(statBuf.st_rdev)) + ":" + std::to_string(minor(statBuf.st_rdev));
    std::string sysDevPath = "/sys/dev/block/" + deviceNumber;
    char realSysDevPath[PATH_MAX] = {};
    if (realpath(sysDevPath.c_str(), realSysDevPath) == nullptr) {
        reason = "failed to resolve device topology";
        return false;
    }

    if (!CheckNoPartitions(realSysDevPath, reason)) {
        return false;
    }
    return CheckNotMounted("/proc/self/mountinfo", deviceNumber, reason);
}

inline bool FileUtil::WriteFile(const std::string &filename, const std::vector<std::string> &lines)
{
    std::ofstream file(filename);
    if (!file.is_open()) {
        return false;
    }

    for (const auto &line : lines) {
        file << line << std::endl;
    }
    file.flush();
    if (!file) {
        LOG_ERROR("WriteFile: error writing data to '" << filename << "'");
        return false;
    }
    file.close();
    if (!file) {
        LOG_ERROR("WriteFile: error closing file '" << filename << "'");
        return false;
    }
    return SyncFile(filename);
}

inline bool FileUtil::ParseConfigLine(const std::string &line, std::string &key, std::string &value)
{
    std::string parsedLine = line;
    StrUtil::StrTrim(parsedLine);
    if (parsedLine.empty() || parsedLine[0] == '#') {
        return false;
    }

    auto equalPos = parsedLine.find('=');
    if (equalPos == std::string::npos) {
        return false;
    }

    key = parsedLine.substr(0, equalPos);
    value = parsedLine.substr(equalPos + 1);
    StrUtil::StrTrim(key);
    StrUtil::StrTrim(value);
    return !key.empty();
}

inline int64_t FileUtil::FindTargetLine(const std::vector<std::string> &lines, const std::string &key)
{
    int64_t target = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string parsedKey;
        std::string parsedValue;
        if (ParseConfigLine(lines[i], parsedKey, parsedValue) && parsedKey == key) {
            // KVReader::SetItem overwrites duplicate keys, so startup uses the
            // last valid definition. Dynamic writeback must update that same line.
            target = static_cast<int64_t>(i);
        }
    }
    return target;
}

inline bool FileUtil::AppendConfigToLine(std::vector<std::string> &lines, const std::string &key,
                                         const std::string &newConfig)
{
    int index = FindTargetLine(lines, key);
    if (index == -1) {
        return false;
    }

    std::string parsedKey;
    std::string parsedValue;
    if (!ParseConfigLine(lines[index], parsedKey, parsedValue) || parsedKey != key) {
        return false;
    }

    // Preserve the original key and separator formatting, but rebuild the
    // value from the same trimmed representation used by startup parsing.
    // Appending to the raw line would leave trailing whitespace between the
    // existing value and newConfig, for example "/dev/a   :/dev/b".
    auto equalPos = lines[index].find('=');
    auto valueBegin = lines[index].find_first_not_of(" \t", equalPos + 1);
    std::string prefix = valueBegin == std::string::npos ? lines[index] : lines[index].substr(0, valueBegin);
    lines[index] = prefix + parsedValue + newConfig;
    return true;
}

inline bool FileUtil::ReadFile(const std::string &filename, std::vector<std::string> &lines)
{
    std::ifstream file(filename);
    if (!file.is_open()) {
        return false;
    }

    std::string line;
    while (std::getline(file, line)) {
        lines.push_back(line);
    }
    file.close();
    return true;
}

inline bool FileUtil::BackUpFile(const std::string &srcPath, const std::string &destPath)
{
    // 打开源文件
    std::ifstream src(srcPath, std::ios::binary);
    if (!src) {
        LOG_ERROR("BackUpFile: failed to open source file: '" << srcPath << "'");
        return false;
    }

    // 打开目标文件
    std::ofstream dest(destPath, std::ios::binary);
    if (!dest) {
        LOG_ERROR("BackUpFile: failed to open destination file: '" << destPath << "'");
        return false;
    }

    // 文件赋值
    dest << src.rdbuf();
    dest.flush();
    if (!dest) {
        LOG_ERROR("BackUpFile: error writing data from '" << srcPath << "' to '" << destPath << "'");
        return false;
    }
    dest.close();
    if (!dest) {
        LOG_ERROR("BackUpFile: error closing destination file: '" << destPath << "'");
        return false;
    }
    return SyncFile(destPath);
}

inline bool FileUtil::SyncFile(const std::string &filePath)
{
    int32_t fd = open(filePath.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        LOG_ERROR("SyncFile: failed to open file '" << filePath << "', errno=" << errno << " (" << std::strerror(errno)
                                                    << ")");
        return false;
    }

    bool ret = fsync(fd) == 0;
    if (!ret) {
        LOG_ERROR("SyncFile: fsync failed on '" << filePath << "', errno=" << errno << " (" << std::strerror(errno)
                                                << ")");
    }

    int32_t closeRet = close(fd);
    if (closeRet != 0 && ret) {
        LOG_ERROR("SyncFile: failed to close file '" << filePath << "', errno=" << errno << " (" << std::strerror(errno)
                                                     << ")");
        ret = false;
    }
    return ret;
}

inline bool FileUtil::SyncDir(const std::string &dirPath)
{
    int32_t fd = open(dirPath.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        LOG_ERROR("SyncDir: failed to open directory '" << dirPath << "', errno=" << errno << " ("
                                                        << std::strerror(errno) << ")");
        return false;
    }

    bool ret = fsync(fd) == 0;
    if (!ret) {
        LOG_ERROR("SyncDir: fsync failed on '" << dirPath << "', errno=" << errno << " (" << std::strerror(errno)
                                               << ")");
    }

    int32_t closeRet = close(fd);
    if (closeRet != 0 && ret) {
        LOG_ERROR("SyncDir: failed to close directory '" << dirPath << "', errno=" << errno << " ("
                                                         << std::strerror(errno) << ")");
        ret = false;
    }
    return ret;
}

inline bool FileUtil::RenameFile(const std::string &oldPath, const std::string &newPath)
{
    if (oldPath == newPath) {
        LOG_DEBUG("RenameFile: oldPath and newPath are identical, nothing to do.");
        return true;
    }

    if (std::rename(oldPath.c_str(), newPath.c_str()) != 0) {
        int err = errno;
        LOG_ERROR("RenameFile: failed to rename from '" << oldPath << "' to '" << newPath << "', errno=" << err << " ("
                                                        << std::strerror(err) << ")");
        return false;
    }

    return true;
}

inline bool FileUtil::RemoveFile(const std::string &filePath)
{
    return std::remove(filePath.c_str()) == 0;
}
} // namespace bio
} // namespace ock
#endif // HDAGGER_DAGGER_FILE_H
