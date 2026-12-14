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

#ifndef BIO_CLIENT_LOG_H
#define BIO_CLIENT_LOG_H

#include <sys/time.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include "bio_file_util.h"
#include "bio_log.h"
#include "bio_tracepoint_helper.h"

namespace ock {
namespace bio {
using LogFunc = std::function<void(int32_t level, const char *logBuf)>;
constexpr uint32_t SDK_LOG_DIR_MODE = S_IRWXU | S_IRGRP | S_IXGRP;

class BioClientLog {
public:
    enum class Level
    {
        LOG_LEVEL_TRACE = 0,
        LOG_LEVEL_DEBUG = 1,
        LOG_LEVEL_INFO = 2,
        LOG_LEVEL_WARN = 3,
        LOG_LEVEL_ERROR = 4,
        LOG_LEVEL_BUTT
    };

    BioClientLog() = default;

    ~BioClientLog()
    {
        func = nullptr;
    }

    int32_t Initialize(int32_t mode, int32_t level, uint8_t logType, std::string logFilePath)
    {
        minLogLevel = level;
        mMode = mode;
        const char *envVal = std::getenv("BIO_SDK_LOG_ENABLE");
        mUseSpdlog = (envVal != nullptr && std::string(envVal) == "1");
        if (mode == 1) { // 分离部署场景.
            LoggerOptions options;
            options.logType = (uint8_t)logType;
            options.minLogLevel = level;

            if (options.logType == 1) { // file
                auto logDir = logFilePath;
                if (!FileUtil::MakeDirRecursive(logDir, SDK_LOG_DIR_MODE)) {
                    std::cout << "Failed to create log dir." << std::endl;
                    return -1;
                }
                bool result = FileUtil::CanonicalPath(logDir);
                if (!result) {
                    std::cout << "Failed to check log dir." << std::endl;
                    return -1;
                }
                options.path = logDir + "/bio_sdk_" + std::to_string(getpid()) + ".log";
            }

            BIO_TP_START(SDK_BIO_LOG_CREAT_FAIL, &mLogger, nullptr);
            mLogger = Logger::Instance(options);
            BIO_TP_END;
            if (mLogger == nullptr) {
                std::cout << "Failed to create logger instance." << std::endl;
                return -1;
            }
            int32_t ret = -1;
            BIO_TP_START(SDK_BIO_LOG_INIT_FAIL, &ret, -1);
            ret = mUseSpdlog ? mLogger->Init() : mLogger->InitWithoutSpdlog();
            BIO_TP_END;
            if (ret != 0) {
                std::cout << "Failed to init log, ret:" << ret << "." << std::endl;
                return -1;
            }
        }
        if (mUseSpdlog) {
            auto logFunc = [](int level, const char *message) {
                Logger::gInstance->Log(level, message);
            };
            func = logFunc;
        } else {
            func = nullptr;
        }
        return 0;
    }

    void Exit(int32_t mode)
    {
        if (mode == 1) {
            Logger::Destroy();
        }
    }

    inline int32_t GetMinLogLevel() const
    {
        return minLogLevel;
    }

    inline void Log(int level, const std::ostringstream &oss)
    {
        if (func != nullptr) {
            func(level, oss.str().c_str());
        } else {
            struct timeval tv {
            };
            char strTime[24];
            const char *levelName = "unknown";
            if (level >= static_cast<int>(Level::LOG_LEVEL_TRACE) && level < static_cast<int>(Level::LOG_LEVEL_BUTT)) {
                levelName = spdlog::level::to_string_view(static_cast<spdlog::level::level_enum>(level)).data();
            }
            gettimeofday(&tv, nullptr);
            strftime(strTime, sizeof strTime, "%Y-%m-%d %H:%M:%S.", localtime(&tv.tv_sec));
            std::cout << strTime << tv.tv_usec << " " << levelName << " " << oss.str() << std::endl;
        }
    }

    void ResetLogLevel(int32_t level)
    {
        minLogLevel = level;
        if (mMode == 1) {
            if (mLogger != nullptr) {
                mLogger->ResetLogLevel(level);
            }
        }
    }

    static BioClientLog *Instance()
    {
        static auto *instance = new (std::nothrow) BioClientLog();
        return instance;
    }

private:
    LogFunc func = nullptr;
    int32_t minLogLevel = 1;
    int32_t mMode = 0;
    Logger *mLogger = nullptr;
    bool mUseSpdlog = false;
};

#ifndef BIO_CLIENT_LOG_FILENAME
#define BIO_CLIENT_LOG_FILENAME (strrchr(__FILE__, '/') ? strrchr(__FILE__, '/') + 1 : __FILE__)
#endif

#define BASE_LOG(level, args)                                                                                    \
    do {                                                                                                         \
        if ((level) >= BioClientLog::Instance()->GetMinLogLevel()) {                                             \
            std::ostringstream oss;                                                                              \
            oss << "[SDK " << __FUNCTION__ << ":" << BIO_CLIENT_LOG_FILENAME << ":" << __LINE__ << "] " << args; \
            BioClientLog::Instance()->Log(level, oss);                                                           \
        }                                                                                                        \
    } while (0)

#define CLIENT_LOG_TRACE(args) BASE_LOG(static_cast<int>(BioClientLog::Level::LOG_LEVEL_TRACE), args)
#define CLIENT_LOG_DEBUG(args) BASE_LOG(static_cast<int>(BioClientLog::Level::LOG_LEVEL_DEBUG), args)
#define CLIENT_LOG_INFO(args) BASE_LOG(static_cast<int>(BioClientLog::Level::LOG_LEVEL_INFO), args)
#define CLIENT_LOG_WARN(args) BASE_LOG(static_cast<int>(BioClientLog::Level::LOG_LEVEL_WARN), args)
#define CLIENT_LOG_ERROR(args) BASE_LOG(static_cast<int>(BioClientLog::Level::LOG_LEVEL_ERROR), args)
#define CLIENT_LOG_DEBUG_LIMIT(args) BIO_LOG_LIMIT_IF(true, CLIENT_LOG_DEBUG(args))
#define CLIENT_LOG_WARN_LIMIT(args) BIO_LOG_LIMIT_IF(true, CLIENT_LOG_WARN(args))
#define CLIENT_LOG_WARN_LIMIT_IF(condition, args) BIO_LOG_LIMIT_IF(condition, CLIENT_LOG_WARN(args))
#define CLIENT_LOG_ERROR_LIMIT_IF(condition, args) BIO_LOG_LIMIT_IF(condition, CLIENT_LOG_ERROR(args))
} // namespace bio
} // namespace ock
#endif
