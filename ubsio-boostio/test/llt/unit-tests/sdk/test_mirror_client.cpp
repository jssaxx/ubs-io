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

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

#include "gtest/gtest.h"
#include "bio_mock.h"
#include "bio_client_log.h"
#include "bio_client_net.h"
#include "bio_execution.h"
#include "bio_monotonic.h"
#include "bio_trace.h"
#include "bio_tracepoint_helper.h"

#define private public
#include "mirror_client.h"
#undef private

using namespace ock::bio;

TEST(TestMirrorClient, rejects_zero_remote_memory_block_size_and_closes_received_fd)
{
    std::unique_ptr<std::FILE, decltype(&std::fclose)> backingFile(std::tmpfile(), std::fclose);
    ASSERT_NE(backingFile.get(), nullptr);
    int backingFd = fileno(backingFile.get());
    ASSERT_EQ(ftruncate(backingFd, NO_4096), 0);
    ASSERT_EQ(pwrite(backingFd, "a", 1, 0), 1);
    static int receivedFd;
    receivedFd = dup(backingFd);
    ASSERT_GE(receivedFd, 0);
    using agent::BioClientAgent;
    using net::BioClientNet;
    using CreatePool = BResult (*)(BioClientAgent *, pid_t, uint64_t &, int32_t &, uint64_t &, uint64_t &);
    MOCKER_CPP(&BioClientAgent::CreateDataMessageMemPool, CreatePool)
        .stubs()
        .will(invoke(
            +[](BioClientAgent *, pid_t, uint64_t &poolSize, int32_t &, uint64_t &, uint64_t &blockSize) -> BResult {
                poolSize = NO_4096;
                blockSize = 0;
                return BIO_OK;
            }));
    using ReceiveFds = BResult (*)(BioClientNet *, const BioNodeId &, int32_t *, uint32_t);
    MOCKER_CPP(&BioClientNet::ReceiveFds, ReceiveFds)
        .expects(once())
        .will(invoke(+[](BioClientNet *, const BioNodeId &, int32_t *receivedFds, uint32_t) -> BResult {
            receivedFds[0] = receivedFd;
            return BIO_OK;
        }));

    MirrorClient client(SEPARATES);
    EXPECT_EQ(client.CreateDataMessageMemRemote(), BIO_ERR);
    int fdStatus = fcntl(receivedFd, F_GETFD);
    EXPECT_EQ(fdStatus, -1);
    if (fdStatus != -1) {
        close(receivedFd);
    }
    char firstByte = '\0';
    EXPECT_EQ(pread(backingFd, &firstByte, 1, 0), 1);
    EXPECT_EQ(firstByte, 'a');
    GlobalMockObject::verify();
}

TEST(TestMirrorClient, incomplete_view_releases_strategies_before_retry)
{
    using agent::BioClientAgent;
    using NodeView = std::map<CmNodeId, CmNodeInfo, CmNodeIdCmp>;
    using PtView = std::map<uint16_t, CmPtInfo>;
    using GetNodeView = BResult (*)(BioClientAgent *, uint64_t &, NodeView &);
    using GetPtView = BResult (*)(BioClientAgent *, uint64_t &, PtView &);
    using GetLocalNode = BResult (*)(BioClientAgent *, uint16_t &, CmNodeId &);
    constexpr BResult success = BIO_OK;
    MOCKER_CPP(&BioClientAgent::GetClusterNodeView, GetNodeView).stubs().will(returnValue(success));
    MOCKER_CPP(&BioClientAgent::GetPtView, GetPtView)
        .stubs()
        .will(invoke(+[](BioClientAgent *, uint64_t &, PtView &view) -> BResult {
            view.emplace(1, CmPtInfo{});
            return BIO_OK;
        }));
    MOCKER_CPP(&BioClientAgent::GetLocalNodeInfo, GetLocalNode).stubs().will(returnValue(success));

    MirrorClient client(SEPARATES);
    EXPECT_EQ(client.LoadOriginViewImpl(), BIO_INNER_RETRY);
    EXPECT_TRUE(client.mIoStrategy.empty());
    client.mNodeView.emplace(CmNodeId{0, 1}, CmNodeInfo{});
    EXPECT_EQ(client.LoadOriginViewImpl(), BIO_OK);
    EXPECT_EQ(client.mIoStrategy.count(1), 1U);
    client.FreeIoStrategy();
    GlobalMockObject::verify();
}

TEST(TestMirrorClient, standalone_delete_checks_identity_and_erases_matching_flow_without_delay)
{
    constexpr uint16_t ptId = 3;
    constexpr uint64_t flowId = 99;
    MirrorClient client(STANDALONE);
    ASSERT_EQ(client.Insert(ptId), BIO_OK);
    MirrorClient::UpdateParams params{ ptId, 2, flowId, false, 0, 0 };
    ASSERT_EQ(client.Update(params), BIO_OK);

    client.Delete(ptId + 1, flowId);
    EXPECT_EQ(client.mFlowMap.size(), 1);
    client.Delete(ptId, flowId + 1);
    EXPECT_EQ(client.mFlowMap.size(), 1);

    CmPtInfo ptInfo;
    ptInfo.ptId = ptId;
    ptInfo.version = 2;
    ptInfo.state = CM_PT_NORMAL;
    client.mPtView.emplace(ptId, ptInfo);
    client.Delete(ptId, flowId);
    EXPECT_TRUE(client.mFlowMap.empty());
}
