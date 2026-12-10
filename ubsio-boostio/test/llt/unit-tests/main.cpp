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

#include <gtest/gtest.h>
#include <mockcpp/mockcpp.hpp>
#include "bdm_core.h"
#include "bio_server.h"
#include "bio_server_c.h"
#include "flow_manager.h"
#include "htracer.h"
#include "server/cm_server_monitor.h"
#include "server/cm_server_view.h"
#include "test_cm.h"
#include "test_common.h"
#include "test_disk.h"
#include "test_htracer.h"
#include "test_net.h"
#include "test_underfs.h"
#include "test_wcache.h"
#include "ut_common.h"
#include "wcache_manager.h"

using namespace ock::bio;
using namespace ock::htracer;

extern void RunUringScenario();
extern "C" void __gcov_dump(void);

static bool DiskPathInvalid()
{
    std::string filename = "./ubsio_old.conf";
    std::string target = "/dev/sdxx:/dev/sdyy";
    std::ifstream file(filename);
    std::string line;
    while (getline(file, line)) {
        if (line.find(target) != std::string::npos) {
            return true;
        }
    }
    return false;
}

int main(int argc, char *argv[])
{
    if (getenv("BOOSTIO_URING_TEST_CHILD") != nullptr) {
        ::testing::InitGoogleTest(&argc, argv);
        RunUringScenario();
        __gcov_dump();
        _exit(::testing::Test::HasFailure() ? 1 : 0);
    }

    TestCm::Stub();
    TestHtracer::Stub();
    TestUnderFs::Stub();
    (void)system("rm -rf test1");
    (void)system("rm -rf test2");
    (void)system("rm -rf ceph");
    (void)system("rm -rf conf");
    (void)system("rm -rf underfs");
    (void)system("mkdir -p underfs");
    (void)system("cp ../configs/* ./");
    (void)system("sed -i 's/ubsio.mem.size_in_gb = .*/ubsio.mem.size_in_gb = 1/g' ./ubsio_old.conf");
    (void)system("sed -i 's/ubsio.cm.zk_host =.*/ubsio.cm.zk_host = 127.0.0.1:2181/g' ./ubsio_old.conf");
    (void)system("sed -i 's#ubsio.log.path = .*#ubsio.log.path = .#g' ./ubsio_old.conf");
    (void)system("sed -i 's#ubsio.underfs.root_path = .*"
                 "#ubsio.underfs.root_path = ./underfs#g' ./ubsio_old.conf");
    if (DiskPathInvalid()) {
        TestDisk::Stub();
        (void)system("sed -i 's/ubsio.disk.path = .*/ubsio.disk.path = test1:test2/g' ./ubsio_old.conf");
        (void)system("touch test1");
        (void)system("touch test2");
    }
    (void)system("sed -i 's#ubsio.log.level = info#ubsio.log.level = debug#g' ./ubsio_old.conf");
    (void)system("sed -i 's#ubsio.underfs.ceph.cfg.path = /etc/ceph/ceph.conf"
                 "#ubsio.underfs.ceph.cfg.path = ./ceph.conf#g' ./ubsio_old.conf");
    (void)system("sed -i 's#ubsio.net.tls.enable.switch = true"
                 "#ubsio.net.tls.enable.switch = false#g' ./ubsio_old.conf");
    (void)system("touch ceph.conf");

    std::cout << "Start boostio tester begin..." << std::endl;
    auto ret = BioInitialize(WorkerMode::CONVERGENCE, nullptr);
    if (ret != RET_CACHE_OK) {
        std::cout << "boostio initialize failed, result:" << ret << "." << std::endl;
        return -1;
    }
    std::cout << "Start boostio tester success." << std::endl;

    ::testing::InitGoogleTest(&argc, argv);
    int runRet = RUN_ALL_TESTS();

    (void)system("rm -rf conf");
    (void)system("rm -rf ceph.conf");
    (void)system("rm -rf underfs");
    sleep(NO_60);

    BioExit();
    std::cout << "Exit boostio tester success." << std::endl;
    return runRet;
}
