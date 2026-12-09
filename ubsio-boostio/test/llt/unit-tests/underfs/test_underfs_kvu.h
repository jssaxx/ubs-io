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

#ifndef BOOSTIO_TEST_UNDERFS_KVU_H
#define BOOSTIO_TEST_UNDERFS_KVU_H

#include "gtest/gtest.h"
#include "kvu/kvu_api.h"

namespace ock {
namespace bio {
/* kvu 后端 UT（载体 kvu_mock.cpp，不依赖 libkvapi）：
 * 每用例持有独立 kvu_ctx，SetUp/TearDown 清空 mock 设备（“干净盘”） */
class TestUnderFsKvu : public testing::Test {
protected:
    void SetUp() override;
    void TearDown() override;

    kvu_ctx_t *mCtx{nullptr};
};
} // namespace bio
} // namespace ock

#endif // BOOSTIO_TEST_UNDERFS_KVU_H
