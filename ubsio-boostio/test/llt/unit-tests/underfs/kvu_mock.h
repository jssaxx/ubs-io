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
/* UT 夹具辅助：清空全部 mock 设备（每用例“干净盘”）、设备键计数（删净断言），
 * 多设备用例所需的按设备观察项（指定设备的键数与打开引用数、累计打开次数、存活迭代器），
 * 以及故障注入（按设备名注入打开失败、迭代器出错、元数据查询出错、设备 key 上限不足） */
void KvuMockResetForTest();
void KvuMockClearFaultsForTest();
uint32_t KvuMockRawCountForTest();
uint32_t KvuMockDevKeyCountForTest(const char *device);
uint32_t KvuMockDevOpenRefsForTest(const char *device);
uint64_t KvuMockOpenTotalForTest();     /* 进程内累计成功打开次数（不随复位清零） */
uint32_t KvuMockLiveIteratorsForTest(); /* 已创建且尚未销毁的迭代器个数 */
void KvuMockFailOpenForTest(const char *device);
void KvuMockFailIterCreateForTest(const char *device);
void KvuMockFailIterNextForTest(const char *device, uint32_t afterRecords);
void KvuMockFailMetaForTest(const char *device);
void KvuMockSetMaxKeyLenForTest(const char *device, uint32_t maxKeyLen);
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // BOOSTIO_TEST_UNDERFS_KVU_MOCK_H
