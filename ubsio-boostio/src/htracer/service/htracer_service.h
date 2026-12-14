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

#ifndef HTRACE_SERVICE_H
#define HTRACE_SERVICE_H

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include "htracer.h"

namespace ock {
namespace htracer {
class HTracerService {
public:
    static HTracerService &GetInstance()
    {
        static HTracerService sevice;
        return sevice;
    }

    int32_t StartUp(const std::string &dumpDir);

    void ShutDown();
    static bool mDumpEnable;

    HTracerService(const HTracerService &) = delete;

    HTracerService &operator=(const HTracerService &) = delete;

    HTracerService(HTracerService &&) = delete;

    HTracerService &operator=(HTracerService &&) = delete;

    std::string GetTraceInfo();

    void ClearTraceInfo();

    void OverrideWrite(std::stringstream &ss);

private:
    void GenerateTraceStream(std::stringstream &ss, bool needTotal = false);

    void DumpTraceInfos();

    void DumpTraceInfoPeriod();

    void WriteTraceInfo(std::stringstream &ss);

    int PrepareDumpFile(const std::string &dumpDir);

    void CreateHeadLine();

    void StartDump();

    HTracerService() = default;

    ~HTracerService() = default;

private:
    off_t writePos{0};
    std::string dumpFilePath;
    std::string headline;
    std::thread mDumpThread;
    std::condition_variable mDumpCond;
    std::mutex mDumpLock;
    bool mIsRunning{false};
};
} // namespace htracer
} // namespace ock
#endif // HTRACE_SERVICE_H
