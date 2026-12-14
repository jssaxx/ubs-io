/* Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
 * ubs-io is licensed under the Mulan PSL v2. */
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
extern "C" {
#include "nds_api.h"
}
#include "stub_control.h"

struct nds_io_ctx {
    std::deque<nds_io_event> events;
};

namespace {
std::mutex stateMutex;
std::unordered_map<std::string, long long> results;
std::unordered_map<std::string, int> calls;
std::vector<nds_mem_range> registeredMemory;

long long Result(const char *name, long long fallback = 0)
{
    std::lock_guard<std::mutex> lock(stateMutex);
    ++calls[name];
    auto found = results.find(name);
    return found == results.end() ? fallback : found->second;
}

bool IsRegistered(const nds_io_cb &request)
{
    std::lock_guard<std::mutex> lock(stateMutex);
    return std::all_of(request.iov, request.iov + request.iov_cnt, [](const nds_io_vec &iov) {
        return std::any_of(registeredMemory.begin(), registeredMemory.end(), [&](const nds_mem_range &range) {
            return iov.buf_addr >= range.addr && iov.buf_len <= range.size &&
                   iov.buf_addr - range.addr <= range.size - iov.buf_len;
        });
    });
}

bool IsValidMemoryDesc(const nds_mem_desc *desc)
{
    return desc != nullptr && desc->ranges != nullptr && desc->nr > 0 && desc->nr <= NDS_MEM_MAX_RANGES &&
           desc->flags == 0 &&
           std::all_of(desc->reserved, desc->reserved + 4, [](uint64_t value) { return value == 0; });
}
} // namespace

extern "C" void FakeNdsReset()
{
    std::lock_guard<std::mutex> lock(stateMutex);
    results.clear();
    calls.clear();
}

extern "C" void FakeNdsSetResult(const char *name, long long result)
{
    std::lock_guard<std::mutex> lock(stateMutex);
    results[name] = result;
}

extern "C" int FakeNdsGetCallCount(const char *name)
{
    std::lock_guard<std::mutex> lock(stateMutex);
    return calls[name];
}

extern "C" int nds_init(nds_init_param *param)
{
    const int ret = Result("nds_init");
    if (ret == 0) {
        param->version = static_cast<uint32_t>(Result("nds_init_version", 1)); // Driver UAPI 0.1
    }
    return ret;
}

extern "C" int nds_exit()
{
    const int ret = Result("nds_exit");
    std::lock_guard<std::mutex> lock(stateMutex);
    registeredMemory.clear();
    return ret;
}

extern "C" int nds_register_fs(const nds_fs_desc *)
{
    return Result("nds_register_fs");
}
extern "C" int nds_unregister_fs(const nds_fs_desc *)
{
    return Result("nds_unregister_fs");
}

extern "C" int nds_register_mem(const nds_mem_desc *desc)
{
    const int ret = Result("nds_register_mem");
    if (ret != 0) {
        return ret;
    }
    if (!IsValidMemoryDesc(desc)) {
        return -EINVAL;
    }
    std::lock_guard<std::mutex> lock(stateMutex);
    registeredMemory.insert(registeredMemory.end(), desc->ranges, desc->ranges + desc->nr);
    return 0;
}

extern "C" int nds_unregister_mem(const nds_mem_desc *desc)
{
    if (!IsValidMemoryDesc(desc)) {
        return -EINVAL;
    }
    std::lock_guard<std::mutex> lock(stateMutex);
    auto remaining = registeredMemory;
    for (uint32_t i = 0; i < desc->nr; ++i) {
        const auto &range = desc->ranges[i];
        const auto entry = std::find_if(remaining.begin(), remaining.end(),
                                        [&](const nds_mem_range &r) { return r.addr == range.addr; });
        if (entry == remaining.end()) {
            return -ENOENT;
        }
        if (entry->size != range.size) {
            return -EINVAL;
        }
        remaining.erase(entry);
    }
    registeredMemory.swap(remaining);
    return 0;
}

extern "C" int nds_io_new_ctx(const nds_io_ctx_param *, nds_io_ctx **ctx)
{
    const int ret = Result("nds_io_new_ctx");
    *ctx = ret == 0 ? new nds_io_ctx{} : nullptr;
    return ret;
}

extern "C" int nds_io_destroy_ctx(nds_io_ctx *ctx)
{
    delete ctx;
    return Result("nds_io_destroy_ctx");
}

extern "C" int nds_io_submit(nds_io_ctx *ctx, int nr, const nds_io_cb *cbs)
{
    const int accepted = Result("nds_io_submit", nr);
    if (accepted <= 0) {
        return accepted;
    }
    nr = std::min(nr, accepted);
    for (int i = 0; i < nr; ++i) {
        const auto &request = cbs[i];
        const bool registered = (request.rw_flags & NDS_IO_F_REGISTERED_MEM) != 0;
        if (registered && !IsRegistered(request)) {
            return i == 0 ? -ERANGE : i;
        }
        (void)Result(registered ? "nds_submit_registered" : "nds_submit_unregistered");
        nds_io_event event{};
        event.user_data = request.user_data;
        uint64_t offset = request.offset;
        for (uint32_t j = 0; j < request.iov_cnt; ++j) {
            const auto &iov = request.iov[j];
            auto *buffer = reinterpret_cast<void *>(iov.buf_addr);
            const ssize_t bytes = request.opcode == NDS_IO_OP_PWRITE ?
                                      pwrite(request.obj.fd, buffer, iov.buf_len, offset) :
                                      pread(request.obj.fd, buffer, iov.buf_len, offset);
            if (bytes < 0) {
                event.res = -errno;
                break;
            }
            event.res += bytes;
            if (bytes != static_cast<ssize_t>(iov.buf_len)) {
                break;
            }
            offset += iov.buf_len;
        }
        event.res = Result("nds_io_completion", event.res);
        ctx->events.push_back(event);
    }
    return nr;
}

extern "C" int nds_io_getevents(nds_io_ctx *ctx, int minNr, int nr, nds_io_event *events, timespec *)
{
    if (minNr != 1 || nr > static_cast<int>(ctx->events.size())) {
        return -EINVAL;
    }
    for (int i = 0; i < nr; ++i) {
        events[i] = ctx->events.front();
        ctx->events.pop_front();
    }
    return nr;
}
