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

#ifndef BOOSTIO_BIO_LOG_H
#define BOOSTIO_BIO_LOG_H

#include <sys/time.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <utility>

#include "spdlog/common.h"
#include "spdlog/spdlog.h"

namespace ock {
namespace bio {
#ifndef BIO_LOG_FILENAME
#define BIO_LOG_FILENAME (strrchr(__FILE__, '/') ? strrchr(__FILE__, '/') + 1 : __FILE__)
#endif

#define BIOLOG_LEVEL_TRACE 0
#define BIOLOG_LEVEL_DEBUG 1
#define BIOLOG_LEVEL_INFO 2
#define BIOLOG_LEVEL_WARN 3
#define BIOLOG_LEVEL_ERROR 4
#define BIOLOG_LEVEL_CRITICAL 5
#define BIOLOG_LEVEL_OFF 6

#define BIO_LOG_RESET_LEVEL(level)                         \
    do {                                                   \
        ock::bio::Logger::gInstance->ResetLogLevel(level); \
    } while (0)

/* for default logger */
#define BIO_LOG_INTERNAL(level, file, line, func, msg)                                                  \
    do {                                                                                                \
        if ((ock::bio::Logger::gInstance != nullptr &&                                                  \
             ock::bio::Logger::gInstance->IsHigherLevel(static_cast<int>(level))) ||                    \
            (ock::bio::Logger::gInstance == nullptr && static_cast<int>(level) >= BIOLOG_LEVEL_ERROR && \
             ock::bio::Logger::IsInitErrorScreenEnabled())) {                                           \
            std::ostringstream oss;                                                                     \
            oss.str("");                                                                                \
            oss.clear();                                                                                \
            oss << "[" << file << ":" << line << "]"                                                    \
                << "[" << func << "] " << msg;                                                          \
            if (ock::bio::Logger::gInstance != nullptr) {                                               \
                ock::bio::Logger::gInstance->Log(level, oss.str());                                     \
            } else {                                                                                    \
                ock::bio::Logger::LogToStdErr(level, oss.str());                                        \
            }                                                                                           \
        }                                                                                               \
    } while (0)

#define LOG_CRITICAL(msg) BIO_LOG_INTERNAL(BIOLOG_LEVEL_CRITICAL, BIO_LOG_FILENAME, __LINE__, __FUNCTION__, msg)
#define LOG_ERROR(msg) BIO_LOG_INTERNAL(BIOLOG_LEVEL_ERROR, BIO_LOG_FILENAME, __LINE__, __FUNCTION__, msg)
#define LOG_WARN(msg) BIO_LOG_INTERNAL(BIOLOG_LEVEL_WARN, BIO_LOG_FILENAME, __LINE__, __FUNCTION__, msg)
#define LOG_INFO(msg) BIO_LOG_INTERNAL(BIOLOG_LEVEL_INFO, BIO_LOG_FILENAME, __LINE__, __FUNCTION__, msg)
#define LOG_DEBUG(msg) BIO_LOG_INTERNAL(BIOLOG_LEVEL_DEBUG, BIO_LOG_FILENAME, __LINE__, __FUNCTION__, msg)
#define LOG_TRACE(msg) BIO_LOG_INTERNAL(BIOLOG_LEVEL_TRACE, BIO_LOG_FILENAME, __LINE__, __FUNCTION__, msg)

// Each call site shares its one-second window across threads. Other errors can bypass the limit.
#define BIO_LOG_LIMIT_IF(condition, logStatement)            \
    do {                                                     \
        static ock::bio::LogRateLimiter bioLogRateLimiter;   \
        if (!(condition) || bioLogRateLimiter.ShouldLog()) { \
            logStatement;                                    \
        }                                                    \
    } while (0)

#define LOG_WARN_LIMIT(msg) BIO_LOG_LIMIT_IF(true, LOG_WARN(msg))
#define LOG_ERROR_LIMIT(msg) BIO_LOG_LIMIT_IF(true, LOG_ERROR(msg))

#define BIO_LOG_STD_ERR(msg)                                          \
    do {                                                              \
        std::ostringstream oss;                                       \
        oss << "[" << BIO_LOG_FILENAME << ":" << __LINE__ << "]"      \
            << "[" << __FUNCTION__ << "] " << msg;                    \
        ock::bio::Logger::LogToStdErr(BIOLOG_LEVEL_ERROR, oss.str()); \
    } while (0)

#define ChkTrueNot(ARGS, RET)                     \
    do {                                          \
        if (__builtin_expect(!(ARGS), 0) != 0) {  \
            LOG_ERROR("Check Failed: " << #ARGS); \
            return RET;                           \
        }                                         \
    } while (0)

#define ChkTrueExNot(ARGS)                        \
    do {                                          \
        if (__builtin_expect(!(ARGS), 0) != 0) {  \
            LOG_ERROR("Check Failed: " << #ARGS); \
            return;                               \
        }                                         \
    } while (0)

#define ChkTrueVoid(ARGS, MSG)                                   \
    do {                                                         \
        if (__builtin_expect(!(ARGS), 0) != 0) {                 \
            LOG_ERROR("Check Failed: " << #ARGS << ", " << MSG); \
            return;                                              \
        }                                                        \
    } while (0)

#define ChkTrue(ARGS, RET, MSG)                                  \
    do {                                                         \
        if (__builtin_expect(!(ARGS), 0) != 0) {                 \
            LOG_ERROR("Check Failed: " << #ARGS << ", " << MSG); \
            return RET;                                          \
        }                                                        \
    } while (0)

struct LoggerOptions {
    uint8_t logType = 0;
    int32_t minLogLevel = 0;
    uint32_t rotationFileSizeInMB = 50;
    uint32_t rotationFileCount = 20;
    std::string path;
};

// Share one instance across threads to emit at most one log per second.
class LogRateLimiter {
public:
    bool ShouldLog()
    {
        const int64_t now =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        int64_t next = mNextLogUs.load(std::memory_order_relaxed);
        return now >= next && mNextLogUs.compare_exchange_strong(next, now + 1000000, std::memory_order_relaxed);
    }

private:
    std::atomic<int64_t> mNextLogUs{0};
};

class Logger {
public:
    static Logger *Instance(const LoggerOptions &options);
    static void Destroy();

    explicit Logger(LoggerOptions options) : mOptions(std::move(options)) {}

    int32_t InitWithoutSpdlog();
    int32_t Init();
    void Exit();

    int32_t Log(int level, const std::string &message) const;

    static void LogToStdErr(int32_t level, const std::string &message);

    static void SetInitErrorScreenEnabled(bool enabled) noexcept;

    static bool IsInitErrorScreenEnabled() noexcept;

    void ResetLogLevel(int32_t logLevel);

    inline bool IsHigherLevel(int nowLevel) const
    {
        return nowLevel >= mOptions.minLogLevel;
    }

    static Logger *gInstance;

private:
    static bool ValidateParams(const LoggerOptions &options);

private:
    std::shared_ptr<spdlog::logger> mSpdLogger; /* spd logger for normal log */
    LoggerOptions mOptions;

private:
    static std::mutex gMutex;
    static bool gInited;
    static std::atomic<bool> gInitErrorScreenEnabled;
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_BIO_LOG_H
