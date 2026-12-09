/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.

 * ubs-io is licensed under the Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *      http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FIT FOR A
 * PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

#ifndef BOOSTIO_TEST_UNDERFS_KVU_MOCK_H
#define BOOSTIO_TEST_UNDERFS_KVU_MOCK_H

/*
 * kvu UT 内存设备夹具（DEBUG_UT 构建生效）：
 * 声明随 kvu_mock.cpp（同目录）提供实现的测试辅助接口，供 UT 用例直接操作
 * mock 设备侧状态；产品树 kvu_internal.h 不含任何夹具声明。
 */

#include "kvu/kvu_api.h"

namespace ock {
namespace bio {
namespace kvu {
/* UT 夹具辅助：清空 mock 设备（每用例“干净盘”）、
 * 直接注入原始设备 KV（构造任意设备侧状态）与设备键计数（删净断言） */
void KvuMockResetForTest();
BResult KvuMockRawPutForTest(const uint8_t *key, uint32_t keyLen, const uint8_t *val, uint32_t valLen);
uint32_t KvuMockRawCountForTest();
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // BOOSTIO_TEST_UNDERFS_KVU_MOCK_H
