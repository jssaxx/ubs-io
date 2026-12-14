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

/*
 * kvu 后端 UT（载体 kvu_mock.cpp，不依赖 libkvapi）：
 * 单值直存/512 对齐读/键映射/对象元数据（mtime）/错误码映射，全部经 kvu_* 6 方法入口，
 * 薄透传为产品同一份实现（kvu_store.cpp），mock 仅替换设备层；对象语义正确性由
 * libkvapi_sim（E2E 联调）与 mock（UT）共同承载。
 * 多设备用例：设备列表以逗号分隔，key 按哈希落到一块设备；各 mock 设备为独立存储，
 * 写后可读/可查/可删即证明各方法对同一 key 选中了同一块设备。
 */

#include "test_underfs_kvu.h"

#include <cstring>
#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "bio_err.h"
#include "file_system.h"
#include "gtest/gtest.h"
#include "kvu/kvu_internal.h"
#include "kvu_mock.h"
#include "kvu_system.h"
#include "underfs.h"
#include "underfs_config.h"

using namespace ock::bio;
using namespace ock::bio::kvu;

namespace {
constexpr uint32_t LEN_4M = 4194304; /* 4 MiB：UBSIO 单次 IO / slice 粒度（不再是对象长度上限） */

kvu_params_t DefaultParams()
{
    kvu_params_t p;
    p.device = "/dev/kvsim";
    p.libPath = nullptr;
    p.keyspace = "ubsio";
    return p;
}

/* 生成可校验的伪随机数据（位置哈希填充） */
void FillPattern(uint8_t *buf, uint32_t len, uint8_t seed)
{
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = static_cast<uint8_t>((seed + i * 31u) & 0xFF);
    }
}

bool CheckPattern(const uint8_t *buf, uint32_t len, uint8_t seed)
{
    for (uint32_t i = 0; i < len; i++) {
        if (buf[i] != static_cast<uint8_t>((seed + i * 31u) & 0xFF)) {
            return false;
        }
    }
    return true;
}

/* kvu_list 收集回调 */
struct ListCollector {
    std::unordered_map<std::string, std::pair<uint64_t, uint64_t>> items;
    size_t limit = 0; /* 0 = 不限 */
    size_t calls = 0; /* 回调调用次数：验证回调要求停止后不再枚举后续设备 */
};
int CollectCb(void *user, const char *key, uint64_t size, uint64_t mtime)
{
    auto *c = static_cast<ListCollector *>(user);
    c->calls++;
    c->items.emplace(key, std::make_pair(size, mtime));
    if (c->limit != 0 && c->items.size() >= c->limit) {
        return 1;
    }
    return 0;
}

/* 多设备上下文：独立于夹具 mCtx（单设备），用例结束自动 kvu_stop */
struct MultiDevCtx {
    kvu_ctx_t *ctx{nullptr};

    ~MultiDevCtx()
    {
        if (ctx != nullptr) {
            kvu_stop(ctx);
        }
    }
};

/* 以逗号分隔的设备列表打开多设备上下文 */
bool OpenMultiDev(MultiDevCtx &m, const char *devices)
{
    kvu_params_t p = DefaultParams();
    p.device = devices;
    return kvu_init(&p, &m.ctx) == BIO_OK;
}

/* 第 d 块设备的名字：prefix + 十进制编号 */
std::string DevName(const char *prefix, int d)
{
    return std::string(prefix) + std::to_string(d);
}

/* 选设备的参照值：不依赖被测代码，按“std::hash(key) % 设备数”直接计算 */
uint32_t HashDevOf(const std::string &key, uint32_t devCount)
{
    return static_cast<uint32_t>(std::hash<std::string>{}(key) % devCount);
}
} // namespace

void TestUnderFsKvu::SetUp()
{
    KvuMockResetForTest(); /* 每用例“干净盘” */
    kvu_params_t p = DefaultParams();
    ASSERT_EQ(kvu_init(&p, &mCtx), BIO_OK);
    ASSERT_NE(mCtx, nullptr);
}

void TestUnderFsKvu::TearDown()
{
    if (mCtx != nullptr) {
        kvu_stop(mCtx);
        mCtx = nullptr;
    }
    KvuMockResetForTest();
}

/* ---- 用例 1：单值 Put/Get（len 边界 + 对象元数据） ---- */

TEST_F(TestUnderFsKvu, SingleValuePutGetLenBoundaries)
{
    const uint32_t lens[] = {1, 512, LEN_4M}; /* 4 MiB 单值直存（无分块） */
    uint32_t putCnt = 0;
    for (uint32_t len : lens) {
        std::string key = "kvu/single/len" + std::to_string(len);
        std::vector<uint8_t> val(len);
        FillPattern(val.data(), len, 7);
        uint64_t before = static_cast<uint64_t>(time(nullptr));
        ASSERT_EQ(kvu_put(mCtx, key.c_str(), val.data(), len, 1000), BIO_OK) << "len:" << len;
        uint64_t after = static_cast<uint64_t>(time(nullptr));
        putCnt++;

        std::vector<uint8_t> out(len);
        ASSERT_EQ(kvu_get(mCtx, key.c_str(), out.data(), len, 0), BIO_OK) << "len:" << len;
        EXPECT_TRUE(CheckPattern(out.data(), len, 7)) << "len:" << len;

        /* 对象元数据（第 17 符号路径）：size 精确，mtime 为设备侧写入时刻（入参 1000
         * 被忽略） */
        uint64_t size = 0;
        uint64_t mtime = 0;
        ASSERT_EQ(kvu_stat(mCtx, key.c_str(), &size, &mtime), BIO_OK) << "len:" << len;
        EXPECT_EQ(size, len) << "len:" << len;
        EXPECT_GE(mtime, before) << "len:" << len;
        EXPECT_LE(mtime, after) << "len:" << len;
        EXPECT_EQ(KvuMockRawCountForTest(), putCnt) << "len:" << len; /* 每对象单 KV（无续块） */
    }
}

/* ---- 用例 2：Get 任意偏移（512 对齐透明性 + 越界交集语义） ---- */

TEST_F(TestUnderFsKvu, GetOffsetVariants)
{
    uint32_t len = 10000;
    std::vector<uint8_t> val(len);
    FillPattern(val.data(), len, 9);
    ASSERT_EQ(kvu_put(mCtx, "kvu/offs", val.data(), len, 2000), BIO_OK);

    const uint64_t offs[] = {0, 1, 511, 512, 1023, 4097, 9919}; /* 含非 512 倍数 */
    for (uint64_t off : offs) {
        uint32_t readLen = 333; /* 非 512 倍数长度：对齐透明性 */
        if (off + readLen > len) {
            readLen = (uint32_t)(len - off);
        }
        std::vector<uint8_t> out(readLen);
        ASSERT_EQ(kvu_get(mCtx, "kvu/offs", out.data(), readLen, off), BIO_OK) << "off:" << off;
        /* 期望按对象偏移对照源缓冲：CheckPattern 的期望自索引 0 起，不适用于非 0 偏移 */
        EXPECT_EQ(memcmp(out.data(), val.data() + off, readLen), 0) << "off:" << off;
    }

    /* off >= totalLen：读 0 有效字节返回 BIO_OK（越界交集语义） */
    uint8_t dummy[16] = {0};
    EXPECT_EQ(kvu_get(mCtx, "kvu/offs", dummy, sizeof(dummy), len), BIO_OK);
    EXPECT_EQ(kvu_get(mCtx, "kvu/offs", dummy, sizeof(dummy), len + 1), BIO_OK);

    /* 末段部分越界：截断到对象尾（有效 10 字节） */
    uint64_t tailOff = len - 10;
    uint8_t tail[32] = {0};
    ASSERT_EQ(kvu_get(mCtx, "kvu/offs", tail, sizeof(tail), tailOff), BIO_OK);
    EXPECT_EQ(memcmp(tail, val.data() + tailOff, 10), 0);
}

/* ---- 用例 3：Stat 语义（缺键、超限拒绝） ---- */

TEST_F(TestUnderFsKvu, StatSemantics)
{
    const char *key = "kvu/stat";
    uint32_t len = 2048;
    std::vector<uint8_t> val(len);
    FillPattern(val.data(), len, 5);
    ASSERT_EQ(kvu_put(mCtx, key, val.data(), len, 12345), BIO_OK);

    uint64_t size = 0;
    uint64_t mtime = 0;
    ASSERT_EQ(kvu_stat(mCtx, key, &size, &mtime), BIO_OK);
    EXPECT_EQ(size, len);
    EXPECT_GT(mtime, 0u);

    /* 缺键 */
    EXPECT_EQ(kvu_stat(mCtx, "kvu/not/exist", &size, &mtime), BIO_NOT_EXISTS);
    uint8_t buf[16];
    EXPECT_EQ(kvu_get(mCtx, "kvu/not/exist", buf, sizeof(buf), 0), BIO_NOT_EXISTS);

    /* 超过 4 MiB 不再拒绝：整对象单条 KV 直存，可容纳长度以设备 max_value_len 为准 */
    std::vector<uint8_t> big(LEN_4M + 1);
    FillPattern(big.data(), LEN_4M + 1, 6);
    ASSERT_EQ(kvu_put(mCtx, "kvu/big", big.data(), LEN_4M + 1, 1), BIO_OK);
    ASSERT_EQ(kvu_stat(mCtx, "kvu/big", &size, &mtime), BIO_OK);
    EXPECT_EQ(size, LEN_4M + 1);
    EXPECT_EQ(KvuMockRawCountForTest(), 2u); /* 每对象单 KV（kvu/stat 与 kvu/big） */
}

/* ---- 用例 4：mtime 由设备侧记录（覆盖写更新） ---- */

TEST_F(TestUnderFsKvu, MtimeRecordedAndUpdatedOnOverwrite)
{
    uint8_t v1[64] = {0};
    uint8_t v2[64] = {0};
    FillPattern(v1, sizeof(v1), 11);
    FillPattern(v2, sizeof(v2), 12);

    ASSERT_EQ(kvu_put(mCtx, "kvu/mtime", v1, sizeof(v1), 1), BIO_OK);
    uint64_t size = 0;
    uint64_t m1 = 0;
    ASSERT_EQ(kvu_stat(mCtx, "kvu/mtime", &size, &m1), BIO_OK);
    EXPECT_EQ(m1, static_cast<uint64_t>(time(nullptr))); /* 写入时刻（秒级） */

    ASSERT_EQ(kvu_put(mCtx, "kvu/mtime", v2, sizeof(v2), 2), BIO_OK);
    uint64_t m2 = 0;
    ASSERT_EQ(kvu_stat(mCtx, "kvu/mtime", &size, &m2), BIO_OK);
    EXPECT_GE(m2, m1); /* 覆盖写刷新（同秒允许相等） */

    /* 覆盖后读新值 */
    uint8_t out[64];
    ASSERT_EQ(kvu_get(mCtx, "kvu/mtime", out, sizeof(out), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out, sizeof(out), 12));
}

/* ---- 用例 5：Delete（单 KV 删净、幂等、缺键） ---- */

TEST_F(TestUnderFsKvu, DeleteSemantics)
{
    std::vector<uint8_t> val(600);
    FillPattern(val.data(), 600, 21);
    ASSERT_EQ(kvu_put(mCtx, "kvu/del", val.data(), 600, 1), BIO_OK);
    EXPECT_EQ(KvuMockRawCountForTest(), 1u); /* 单 KV（无续块） */

    ASSERT_EQ(kvu_delete(mCtx, "kvu/del"), BIO_OK);
    EXPECT_EQ(KvuMockRawCountForTest(), 0u); /* 删净 */
    uint8_t buf[16];
    EXPECT_EQ(kvu_get(mCtx, "kvu/del", buf, sizeof(buf), 0), BIO_NOT_EXISTS);

    /* 幂等/缺键：再次删除返回 BIO_NOT_EXISTS（kvs_delete_error 语义） */
    EXPECT_EQ(kvu_delete(mCtx, "kvu/del"), BIO_NOT_EXISTS);
    EXPECT_EQ(kvu_delete(mCtx, "kvu/never"), BIO_NOT_EXISTS);
}

/* ---- 用例 6：List（前缀匹配、元数据补齐、空前缀） ---- */

TEST_F(TestUnderFsKvu, ListPrefixAndMeta)
{
    const char *prefix = "kvu/list/p";
    std::vector<uint8_t> val(600);
    FillPattern(val.data(), 600, 31);
    for (int i = 0; i < 5; i++) {
        std::string key = prefix + std::to_string(i);
        ASSERT_EQ(kvu_put(mCtx, key.c_str(), val.data(), 600, 100 + i), BIO_OK);
    }
    /* 非匹配前缀的数据对象 */
    ASSERT_EQ(kvu_put(mCtx, "kvu/other", val.data(), 600, 1), BIO_OK);

    uint64_t before = static_cast<uint64_t>(time(nullptr));
    ListCollector c;
    ASSERT_EQ(kvu_list(mCtx, prefix, CollectCb, &c), BIO_OK);
    EXPECT_EQ(c.items.size(), 5u); /* 仅前缀匹配的 5 个数据对象 */
    for (int i = 0; i < 5; i++) {
        auto it = c.items.find(std::string(prefix) + std::to_string(i));
        ASSERT_NE(it, c.items.end());
        EXPECT_EQ(it->second.first, 600u);  /* size 补齐 */
        EXPECT_GE(it->second.second, before); /* mtime 补齐（设备侧写入时刻） */
    }

    /* 空前缀 = 全量数据对象 */
    ListCollector all;
    ASSERT_EQ(kvu_list(mCtx, "", CollectCb, &all), BIO_OK);
    EXPECT_EQ(all.items.size(), 6u); /* 5 + other */
}

TEST_F(TestUnderFsKvu, ListCapAtThousand)
{
    std::vector<uint8_t> val(64);
    for (int i = 0; i < 1001; i++) {
        std::string key = "kvu/cap/k" + std::to_string(i);
        ASSERT_EQ(kvu_put(mCtx, key.c_str(), val.data(), 64, 1), BIO_OK) << "i:" << i;
    }
    ListCollector c;
    c.limit = 1000; /* 回调侧 1000 条封顶（KvuSystem::List 同款） */
    ASSERT_EQ(kvu_list(mCtx, "kvu/cap/", CollectCb, &c), BIO_OK);
    EXPECT_EQ(c.items.size(), 1000u);
}

/* ---- 用例 7：key 边界（1/3/4/255/256） ---- */

TEST_F(TestUnderFsKvu, KeyLengthBoundaries)
{
    uint8_t val[32];
    FillPattern(val, sizeof(val), 3);

    /* 长度 1：设备侧 '\0' 右填充到 4（映射单射） */
    ASSERT_EQ(kvu_put(mCtx, "a", val, sizeof(val), 1), BIO_OK);
    /* 长度 3 */
    ASSERT_EQ(kvu_put(mCtx, "abc", val, sizeof(val), 1), BIO_OK);
    /* 长度 4 */
    ASSERT_EQ(kvu_put(mCtx, "abcd", val, sizeof(val), 1), BIO_OK);
    /* 长度 255（上限 = 设备 key 硬上限） */
    std::string k255(255, 'x');
    ASSERT_EQ(kvu_put(mCtx, k255.c_str(), val, sizeof(val), 1), BIO_OK);
    /* 长度 256：拒绝（超设备 key 硬上限） */
    std::string k256(256, 'y');
    EXPECT_EQ(kvu_put(mCtx, k256.c_str(), val, sizeof(val), 1), BIO_INVALID_PARAM);
    /* 空键拒绝 */
    EXPECT_EQ(kvu_put(mCtx, "", val, sizeof(val), 1), BIO_INVALID_PARAM);

    /* 填充键与原键读写互不串扰（单射验证） */
    uint8_t out[32];
    ASSERT_EQ(kvu_get(mCtx, "a", out, sizeof(out), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out, sizeof(out), 3));
    ASSERT_EQ(kvu_get(mCtx, "abc", out, sizeof(out), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out, sizeof(out), 3));
    ASSERT_EQ(kvu_get(mCtx, "abcd", out, sizeof(out), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out, sizeof(out), 3));
    ASSERT_EQ(kvu_get(mCtx, k255.c_str(), out, sizeof(out), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out, sizeof(out), 3));

    /* List 恢复用户键长（<4 的右填充键） */
    ListCollector c;
    ASSERT_EQ(kvu_list(mCtx, "", CollectCb, &c), BIO_OK);
    EXPECT_NE(c.items.find("a"), c.items.end());
    EXPECT_NE(c.items.find("abc"), c.items.end());
    EXPECT_NE(c.items.find("abcd"), c.items.end());
    EXPECT_NE(c.items.find(k255), c.items.end());
}

/* ---- 参数校验与错误码映射 ---- */

TEST_F(TestUnderFsKvu, InitParamValidation)
{
    kvu_ctx_t *ctx = nullptr;
    kvu_params_t p = DefaultParams();

    p.device = nullptr;
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    p = DefaultParams();
    p.keyspace = "";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    EXPECT_EQ(kvu_init(nullptr, &ctx), BIO_INVALID_PARAM);
}

TEST_F(TestUnderFsKvu, PutGetParamValidation)
{
    uint8_t val[16] = {0};
    EXPECT_EQ(kvu_put(nullptr, "k", val, 16, 1), BIO_INVALID_PARAM);
    EXPECT_EQ(kvu_put(mCtx, "k", nullptr, 16, 1), BIO_INVALID_PARAM);
    EXPECT_EQ(kvu_put(mCtx, "k", val, 0, 1), BIO_INVALID_PARAM);

    uint8_t buf[16];
    EXPECT_EQ(kvu_get(mCtx, nullptr, buf, 16, 0), BIO_INVALID_PARAM);
    EXPECT_EQ(kvu_get(mCtx, "k", nullptr, 16, 0), BIO_INVALID_PARAM);
    /* len + delta 回绕防御（delta = off % 512）：溢出 uint32 时拒绝，不产生错位读。
     * 单次读长本身不设 UBSIO 侧常量上限（对象上限由设备裁决）。
     * offset 511 → delta 511：len = UINT32_MAX - 510 时 len + delta 恰为 UINT32_MAX + 1。 */
    EXPECT_EQ(kvu_get(mCtx, "k", buf, UINT32_MAX, 1), BIO_INVALID_PARAM);
    EXPECT_EQ(kvu_get(mCtx, "k", buf, UINT32_MAX - 510, 511), BIO_INVALID_PARAM);
    EXPECT_EQ(kvu_delete(mCtx, nullptr), BIO_INVALID_PARAM);
    uint64_t size = 0;
    uint64_t mtime = 0;
    EXPECT_EQ(kvu_stat(mCtx, nullptr, &size, &mtime), BIO_INVALID_PARAM);
    EXPECT_EQ(kvu_list(nullptr, "", CollectCb, nullptr), BIO_INVALID_PARAM);
}

/* ---- KvuSystem 适配层集成（Init/Put/Get/Delete/Stat/List 全链路） ---- */

TEST_F(TestUnderFsKvu, KvuSystemIntegration)
{
    BioConfig::UnderFsConfig conf;
    conf.underFsType = "kvu";
    conf.kvuConfig.device = "/dev/kvsim";
    conf.kvuConfig.keyspace = "ubsio";
    UnderFsConfig::Initialize(conf); /* static 单例（与产品 server 同路径） */

    KvuSystem sys;
    ASSERT_EQ(sys.Init(), BIO_OK);

    std::string key = "kvue2e/slice_000123";
    std::vector<uint8_t> val(3000000); /* 3 MB：小于 4 MiB 的常规对象（单条 KV 直存） */
    FillPattern(val.data(), (uint32_t)val.size(), 61);
    ASSERT_EQ(sys.Put(key.c_str(), reinterpret_cast<const char *>(val.data()), val.size()), BIO_OK);

    std::vector<uint8_t> out(val.size());
    ASSERT_EQ(sys.Get(key.c_str(), reinterpret_cast<char *>(out.data()), out.size(), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out.data(), (uint32_t)out.size(), 61));

    FileSystem::ObjStat stat{};
    ASSERT_EQ(sys.Stat(key.c_str(), stat), BIO_OK);
    EXPECT_EQ(stat.size, val.size());
    EXPECT_GT(stat.time, 0u);

    std::unordered_map<std::string, FileSystem::ObjStat> listing;
    ASSERT_EQ(sys.List("kvue2e/", listing), BIO_OK);
    EXPECT_EQ(listing.size(), 1u);
    EXPECT_EQ(listing.begin()->second.size, val.size());

    ASSERT_EQ(sys.Delete(key.c_str()), BIO_OK);
    ASSERT_EQ(sys.Stat(key.c_str(), stat), BIO_NOT_EXISTS);
    sys.Stop();
}

/* ---- 用例 9：三模式开关矩阵（设计文档第 3.1 / 13.4 节）----
 * 闸门语义：enable=false 或实例未实现 UfsKvDirect 时 KvDirect() 返回空，
 * UfsKv* C ABI 返回 BIO_UFS_KV_UNSUPPORTED，文件语义路径不受影响。
 * DEBUG_UT 下 UnderFs::Instance() 固定 LocalSystem（不实现 KV 通道），
 * 开启路径的直连六方法经直接构造 KvuSystem 验证（本文件既有模式）。 */

/* 编译期证明：KvuSystem 双继承实现 KV 直连通道接口 */
static_assert(std::is_base_of<UfsKvDirect, KvuSystem>::value,
    "KvuSystem must implement UfsKvDirect for the kv direct channel.");

namespace {
BioConfig::UnderFsConfig KvuTestConf(bool enable)
{
    BioConfig::UnderFsConfig conf;
    conf.underFsType = "kvu";
    conf.kvuConfig.device = "/dev/kvsim";
    conf.kvuConfig.keyspace = "ubsio";
    conf.kvuConfig.enable = enable;
    return conf;
}
} // namespace

/* 开关关闭（普通模式/文件块语义模式）：闸门关死，通道不可用 */
TEST_F(TestUnderFsKvu, KvDirectGateDisabled)
{
    UnderFsConfig::Initialize(KvuTestConf(false));
    EXPECT_EQ(UnderFs::KvDirect(), nullptr);
    EXPECT_EQ(UfsKvEnabled(), 0);
    /* C ABI 层：未开启时返回 BIO_UFS_KV_UNSUPPORTED（LocalSystem 场景与 enable=false 同路径） */
    uint8_t buf[8] = {0};
    uint64_t size = 0;
    uint64_t mtime = 0;
    EXPECT_EQ(UfsKvPut("kvkv/unsupported", reinterpret_cast<const char *>(buf), sizeof(buf)),
        BIO_UFS_KV_UNSUPPORTED);
    EXPECT_EQ(UfsKvGet("kvkv/unsupported", reinterpret_cast<char *>(buf), sizeof(buf), 0),
        BIO_UFS_KV_UNSUPPORTED);
    EXPECT_EQ(UfsKvDelete("kvkv/unsupported"), BIO_UFS_KV_UNSUPPORTED);
    EXPECT_EQ(UfsKvStat("kvkv/unsupported", &size, &mtime), BIO_UFS_KV_UNSUPPORTED);
    EXPECT_EQ(UfsKvList("kvkv/", CollectCb, nullptr), BIO_UFS_KV_UNSUPPORTED);
}

/* 开关开启但实例未实现通道（UT 下 Instance 为 LocalSystem）：闸门仍关死（cast 防御） */
TEST_F(TestUnderFsKvu, KvDirectGateCastGuard)
{
    UnderFsConfig::Initialize(KvuTestConf(true));
    EXPECT_EQ(UnderFs::KvDirect(), nullptr);
    EXPECT_EQ(UfsKvEnabled(), 0);
}

/* 开启路径：直连六方法原生 KV 契约往返（整对象/mtime 显式/回调流式 List/无 Stat 文件语义过滤） */
TEST_F(TestUnderFsKvu, KvDirectChannelRoundtrip)
{
    UnderFsConfig::Initialize(KvuTestConf(true));

    KvuSystem sys;
    ASSERT_EQ(sys.Init(), BIO_OK);

    std::string key = "kvkv/direct_000001";
    std::vector<uint8_t> val(1024);
    FillPattern(val.data(), (uint32_t)val.size(), 43);
    uint64_t before = static_cast<uint64_t>(time(nullptr));
    ASSERT_EQ(sys.KvPut(key.c_str(), reinterpret_cast<const char *>(val.data()), val.size()), BIO_OK);
    uint64_t after = static_cast<uint64_t>(time(nullptr));

    /* 整对象读 + offset 部分读（直连保留原生对齐偏移语义） */
    std::vector<uint8_t> out(val.size());
    ASSERT_EQ(sys.KvGet(key.c_str(), reinterpret_cast<char *>(out.data()), out.size(), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out.data(), (uint32_t)out.size(), 43));
    std::vector<uint8_t> offBuf(24);
    ASSERT_EQ(sys.KvGet(key.c_str(), reinterpret_cast<char *>(offBuf.data()), offBuf.size(), 1000), BIO_OK);
    EXPECT_EQ(memcmp(offBuf.data(), val.data() + 1000, offBuf.size()), 0);

    /* mtime 显式（原生 KV 契约，写入时刻由虚拟对象存储侧记录） */
    uint64_t size = 0;
    uint64_t mtime = 0;
    ASSERT_EQ(sys.KvStat(key.c_str(), &size, &mtime), BIO_OK);
    EXPECT_EQ(size, val.size());
    EXPECT_GE(mtime, before);
    EXPECT_LE(mtime, after);

    /* 回调流式 List：size/mtime 取自设备元数据 */
    ListCollector collector;
    ASSERT_EQ(sys.KvList("kvkv/", CollectCb, &collector), BIO_OK);
    ASSERT_EQ(collector.items.size(), 1u);
    EXPECT_EQ(collector.items.begin()->second.first, val.size());
    EXPECT_EQ(collector.items.begin()->second.second, mtime);

    /* 数据面等价：FileSystem Put 写入的对象，KV 直连通道可查可读（同一 kvu_ctx 设备面） */
    std::string key2 = "kvkv/fsbridge";
    std::vector<uint8_t> val2(512);
    FillPattern(val2.data(), (uint32_t)val2.size(), 77);
    ASSERT_EQ(sys.Put(key2.c_str(), reinterpret_cast<const char *>(val2.data()), val2.size()), BIO_OK);
    uint64_t size2 = 0;
    uint64_t mtime2 = 0;
    ASSERT_EQ(sys.KvStat(key2.c_str(), &size2, &mtime2), BIO_OK);
    EXPECT_EQ(size2, val2.size());
    std::vector<uint8_t> out2(val2.size());
    ASSERT_EQ(sys.KvGet(key2.c_str(), reinterpret_cast<char *>(out2.data()), out2.size(), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out2.data(), (uint32_t)out2.size(), 77));

    /* 删除：单 KV 删净，缺键 BIO_NOT_EXISTS（kvu 原生错误码直返） */
    ASSERT_EQ(sys.KvDelete(key.c_str()), BIO_OK);
    ASSERT_EQ(sys.KvStat(key.c_str(), &size, &mtime), BIO_NOT_EXISTS);

    sys.Stop();
}

/* 直连通道参数防御：size_t→uint32 截断前置拒绝（ABI 安全），其余校验由 kvu 层原生契约承载 */
TEST_F(TestUnderFsKvu, KvDirectChannelParamValidation)
{
    KvuSystem sys;
    /* 未初始化：mCtx 未建立，参数拒绝 */
    std::vector<uint8_t> val(16);
    std::vector<uint8_t> out(16);
    uint64_t size = 0;
    uint64_t mtime = 0;
    EXPECT_EQ(sys.KvPut("k", reinterpret_cast<const char *>(val.data()), val.size()), BIO_INVALID_PARAM);
    EXPECT_EQ(sys.KvGet("k", reinterpret_cast<char *>(out.data()), out.size(), 0), BIO_INVALID_PARAM);
    EXPECT_EQ(sys.KvDelete("k"), BIO_INVALID_PARAM);
    EXPECT_EQ(sys.KvStat("k", &size, &mtime), BIO_INVALID_PARAM);
    EXPECT_EQ(sys.KvList("k", CollectCb, nullptr), BIO_INVALID_PARAM);

    /* ABI 截断防御：len > UINT32_MAX 前置拒绝（不落入 uint32 合法区间） */
    UnderFsConfig::Initialize(KvuTestConf(true));
    ASSERT_EQ(sys.Init(), BIO_OK);
    const size_t overflowLen = static_cast<size_t>(UINT32_MAX) + 1;
    EXPECT_EQ(sys.KvPut("kvkv/overflow", reinterpret_cast<const char *>(val.data()), overflowLen),
        BIO_INVALID_PARAM);
    EXPECT_EQ(sys.KvGet("kvkv/overflow", reinterpret_cast<char *>(out.data()), overflowLen, 0),
        BIO_INVALID_PARAM);
    EXPECT_EQ(sys.KvPut("kvkv/overflow", nullptr, 16), BIO_INVALID_PARAM);
    sys.Stop();
}

/* ---- 大值直存：> 4 MiB 单条 KV，不再按 IO_MAX_LEN 拒绝 ----
 * 语义：kvu 层无分片/元数据；整对象一次 store，长度由设备 max_value_len 裁决。
 * 仿真层默认 64 MiB（= 16 × 4 MiB slice 组装上限）。 */

TEST_F(TestUnderFsKvu, LargeValueRoundtrip)
{
    const uint32_t lens[] = {LEN_4M + 1, 5 * LEN_4M, 10 * LEN_4M};
    uint32_t expectKeys = 0;
    for (uint32_t len : lens) {
        std::string key = "kvu/large/len" + std::to_string(len);
        std::vector<uint8_t> val(len);
        FillPattern(val.data(), len, 17);
        ASSERT_EQ(kvu_put(mCtx, key.c_str(), val.data(), len, 1), BIO_OK) << "len:" << len;
        expectKeys++;

        std::vector<uint8_t> out(len);
        ASSERT_EQ(kvu_get(mCtx, key.c_str(), out.data(), len, 0), BIO_OK) << "len:" << len;
        EXPECT_TRUE(CheckPattern(out.data(), len, 17)) << "len:" << len;

        uint64_t size = 0;
        uint64_t mtime = 0;
        ASSERT_EQ(kvu_stat(mCtx, key.c_str(), &size, &mtime), BIO_OK) << "len:" << len;
        EXPECT_EQ(size, len) << "len:" << len;
        EXPECT_GT(mtime, 0u) << "len:" << len;
        EXPECT_EQ(KvuMockRawCountForTest(), expectKeys) << "len:" << len; /* 每对象单 KV */
    }
}

TEST_F(TestUnderFsKvu, LargeValueOffsetRead)
{
    const uint32_t len = 10 * LEN_4M;
    std::vector<uint8_t> val(len);
    FillPattern(val.data(), len, 23);
    ASSERT_EQ(kvu_put(mCtx, "kvu/large/off", val.data(), len, 1), BIO_OK);

    /* 含 512 对齐（直读路径）与非对齐（bounce 裁剪路径）偏移 */
    const uint64_t offs[] = {0, 1, 511, 512, LEN_4M, static_cast<uint64_t>(LEN_4M) + 3};
    for (uint64_t off : offs) {
        std::vector<uint8_t> out(4096);
        ASSERT_EQ(kvu_get(mCtx, "kvu/large/off", out.data(), 4096, off), BIO_OK) << "off:" << off;
        EXPECT_EQ(memcmp(out.data(), val.data() + off, 4096), 0) << "off:" << off;
    }

    /* 末段部分越界：截断到对象尾 */
    std::vector<uint8_t> tail(64, 0);
    ASSERT_EQ(kvu_get(mCtx, "kvu/large/off", tail.data(), 64, len - 16), BIO_OK);
    EXPECT_EQ(memcmp(tail.data(), val.data() + len - 16, 16), 0);
}

TEST_F(TestUnderFsKvu, LargeValueOverwrite)
{
    const uint32_t big = 10 * LEN_4M;
    const uint32_t small = 3 * LEN_4M;
    std::vector<uint8_t> v1(big);
    std::vector<uint8_t> v2(small);
    std::vector<uint8_t> v3(12 * LEN_4M);
    FillPattern(v1.data(), big, 31);
    FillPattern(v2.data(), small, 32);
    FillPattern(v3.data(), static_cast<uint32_t>(v3.size()), 33);

    uint64_t size = 0;
    uint64_t mtime = 0;
    ASSERT_EQ(kvu_put(mCtx, "kvu/large/ow", v1.data(), big, 1), BIO_OK);
    ASSERT_EQ(kvu_put(mCtx, "kvu/large/ow", v2.data(), small, 1), BIO_OK);
    ASSERT_EQ(kvu_stat(mCtx, "kvu/large/ow", &size, &mtime), BIO_OK);
    EXPECT_EQ(size, small); /* 覆盖即整值替换（对象长度收缩） */
    std::vector<uint8_t> out(small);
    ASSERT_EQ(kvu_get(mCtx, "kvu/large/ow", out.data(), small, 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out.data(), small, 32));

    ASSERT_EQ(kvu_put(mCtx, "kvu/large/ow", v3.data(), static_cast<uint32_t>(v3.size()), 1), BIO_OK);
    ASSERT_EQ(kvu_stat(mCtx, "kvu/large/ow", &size, &mtime), BIO_OK);
    EXPECT_EQ(size, v3.size());
    std::vector<uint8_t> out3(v3.size());
    ASSERT_EQ(kvu_get(mCtx, "kvu/large/ow", out3.data(), static_cast<uint32_t>(out3.size()), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out3.data(), static_cast<uint32_t>(out3.size()), 33));
    EXPECT_EQ(KvuMockRawCountForTest(), 1u); /* upsert：覆盖不新增设备键 */
}

TEST_F(TestUnderFsKvu, LargeValueList)
{
    std::vector<uint8_t> big(10 * LEN_4M);
    std::vector<uint8_t> small(4 * LEN_4M);
    FillPattern(big.data(), static_cast<uint32_t>(big.size()), 41);
    FillPattern(small.data(), static_cast<uint32_t>(small.size()), 42);
    ASSERT_EQ(kvu_put(mCtx, "kvu/large/list_big", big.data(), static_cast<uint32_t>(big.size()), 1), BIO_OK);
    ASSERT_EQ(kvu_put(mCtx, "kvu/large/list_small", small.data(), static_cast<uint32_t>(small.size()), 1), BIO_OK);

    ListCollector c;
    ASSERT_EQ(kvu_list(mCtx, "kvu/large/", CollectCb, &c), BIO_OK);
    ASSERT_EQ(c.items.size(), 2u); /* 大对象仍只占一条枚举记录 */
    EXPECT_EQ(c.items.at("kvu/large/list_big").first, big.size());
    EXPECT_EQ(c.items.at("kvu/large/list_small").first, small.size());
}

TEST_F(TestUnderFsKvu, ValueExceedsDeviceCapRejected)
{
    const uint32_t cap = 67108864; /* 仿真层默认上限（64 MiB） */
    std::vector<uint8_t> over(static_cast<size_t>(cap) + 1); /* 内容不参与校验：设备侧拒绝在前 */

    /* 超设备上限：设备侧拒绝（BIO_UFS_IOERR），不落盘 */
    EXPECT_EQ(kvu_put(mCtx, "kvu/large/over", over.data(), static_cast<uint32_t>(over.size()), 1),
        BIO_UFS_IOERR);
    uint64_t size = 0;
    uint64_t mtime = 0;
    EXPECT_EQ(kvu_stat(mCtx, "kvu/large/over", &size, &mtime), BIO_NOT_EXISTS);

    /* 覆盖失败不影响旧值 */
    std::vector<uint8_t> keep(1024);
    FillPattern(keep.data(), static_cast<uint32_t>(keep.size()), 52);
    ASSERT_EQ(kvu_put(mCtx, "kvu/large/keep", keep.data(), static_cast<uint32_t>(keep.size()), 1), BIO_OK);
    EXPECT_EQ(kvu_put(mCtx, "kvu/large/keep", over.data(), static_cast<uint32_t>(over.size()), 1),
        BIO_UFS_IOERR);
    std::vector<uint8_t> out(keep.size());
    ASSERT_EQ(kvu_get(mCtx, "kvu/large/keep", out.data(), static_cast<uint32_t>(out.size()), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out.data(), static_cast<uint32_t>(out.size()), 52));
}

/* KvuSystem 适配层大对象全链路：Put/Get/Stat/List（Stat 返回真实长度，不再 NOT_EXISTS） */
TEST_F(TestUnderFsKvu, KvuSystemLargeValue)
{
    BioConfig::UnderFsConfig conf;
    conf.underFsType = "kvu";
    conf.kvuConfig.device = "/dev/kvsim";
    conf.kvuConfig.keyspace = "ubsio";
    UnderFsConfig::Initialize(conf);

    KvuSystem sys;
    ASSERT_EQ(sys.Init(), BIO_OK);

    const uint32_t len = 6 * LEN_4M;
    std::vector<uint8_t> val(len);
    FillPattern(val.data(), len, 61);
    ASSERT_EQ(sys.Put("kvue2e/large", reinterpret_cast<const char *>(val.data()), len), BIO_OK);

    std::vector<uint8_t> out(len);
    ASSERT_EQ(sys.Get("kvue2e/large", reinterpret_cast<char *>(out.data()), len, 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out.data(), len, 61));

    FileSystem::ObjStat stat{};
    ASSERT_EQ(sys.Stat("kvue2e/large", stat), BIO_OK);
    EXPECT_EQ(stat.size, len);
    EXPECT_GT(stat.time, 0u);

    std::unordered_map<std::string, FileSystem::ObjStat> listing;
    ASSERT_EQ(sys.List("kvue2e/", listing), BIO_OK);
    ASSERT_EQ(listing.size(), 1u);
    EXPECT_EQ(listing.begin()->second.size, len);

    /* 非 512 对齐 offset 部分读 */
    std::vector<uint8_t> part(1000);
    ASSERT_EQ(sys.Get("kvue2e/large", reinterpret_cast<char *>(part.data()), part.size(), 4097), BIO_OK);
    EXPECT_EQ(memcmp(part.data(), val.data() + 4097, part.size()), 0);

    ASSERT_EQ(sys.Delete("kvue2e/large"), BIO_OK);
    ASSERT_EQ(sys.Stat("kvue2e/large", stat), BIO_NOT_EXISTS);
    sys.Stop();
}

/* ---- 多设备：key 按哈希落到一块设备（设计文档 v3.4 第 7.2 节）---- */

TEST_F(TestUnderFsKvu, MultiDeviceKeysSpreadByHash)
{
    MultiDevCtx m;
    ASSERT_TRUE(OpenMultiDev(m, "/dev/kvsim-md0,/dev/kvsim-md1,/dev/kvsim-md2"));

    uint8_t val[64];
    FillPattern(val, sizeof(val), 65);
    uint32_t expected[3] = {0, 0, 0};
    for (int i = 0; i < 200; i++) {
        std::string key = "kvu/md/k" + std::to_string(i);
        ASSERT_EQ(kvu_put(m.ctx, key.c_str(), val, sizeof(val), 1), BIO_OK) << "i:" << i;
        expected[HashDevOf(key, 3)]++;
    }

    /* 各设备键数等于按“std::hash(key) % 设备数”独立推得的期望值：
     * 每个对象恰好落在一块设备，选设备规则与缓存分桶的哈希一致 */
    for (int d = 0; d < 3; d++) {
        EXPECT_EQ(KvuMockDevKeyCountForTest(DevName("/dev/kvsim-md", d).c_str()), expected[d]) << "dev:" << d;
    }
    EXPECT_EQ(expected[0] + expected[1] + expected[2], 200u);
    /* 200 个 key 分散在三块设备上，没有设备只承接极少量对象 */
    for (int d = 0; d < 3; d++) {
        EXPECT_GE(expected[d], 20u) << "dev:" << d;
    }
}

/* 逐个写入、逐个断言各设备键数：期望值由“std::hash(key) % 设备数”独立推得，不由被测代码给出。
 * 任一 key 落错设备，或重复写入时落到另一设备，都会使断言失败 */
TEST_F(TestUnderFsKvu, MultiDevicePlacementFollowsKeyHash)
{
    uint8_t val[16];
    FillPattern(val, sizeof(val), 3);

    /* 两块设备：长度不同的 key 各自按哈希选设备 */
    MultiDevCtx two;
    ASSERT_TRUE(OpenMultiDev(two, "/dev/kvsim-hash0,/dev/kvsim-hash1"));
    const char *twoKeys[] = {"a", "abcd"};
    uint32_t expectedTwo[2] = {0, 0};
    for (size_t i = 0; i < sizeof(twoKeys) / sizeof(twoKeys[0]); i++) {
        ASSERT_EQ(kvu_put(two.ctx, twoKeys[i], val, sizeof(val), 1), BIO_OK) << twoKeys[i];
        expectedTwo[HashDevOf(twoKeys[i], 2)]++;
        for (uint32_t d = 0; d < 2; d++) {
            EXPECT_EQ(KvuMockDevKeyCountForTest(DevName("/dev/kvsim-hash", static_cast<int>(d)).c_str()),
                      expectedTwo[d])
                << "key:" << twoKeys[i] << ", dev:" << d;
        }
    }
    /* 同一 key 重复写入仍落在原设备：upsert 不新增记录（若落到另一设备会多出一条记录） */
    ASSERT_EQ(kvu_put(two.ctx, "a", val, sizeof(val), 1), BIO_OK);
    ASSERT_EQ(kvu_put(two.ctx, "abcd", val, sizeof(val), 1), BIO_OK);
    for (uint32_t d = 0; d < 2; d++) {
        EXPECT_EQ(KvuMockDevKeyCountForTest(DevName("/dev/kvsim-hash", static_cast<int>(d)).c_str()),
                  expectedTwo[d])
            << "dev:" << d;
    }

    /* 三块设备：obj/a、obj/i、obj/q、obj/y 仅一个字符不同，各自按哈希选设备 */
    MultiDevCtx three;
    ASSERT_TRUE(OpenMultiDev(three, "/dev/kvsim-hash2,/dev/kvsim-hash3,/dev/kvsim-hash4"));
    const char *keys[] = {"obj/a", "obj/i", "obj/q", "obj/y"};
    uint32_t expected[3] = {0, 0, 0}; /* 写入到当前 key 为止，各设备键数的期望值 */
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        ASSERT_EQ(kvu_put(three.ctx, keys[i], val, sizeof(val), 1), BIO_OK) << keys[i];
        expected[HashDevOf(keys[i], 3)]++;
        for (uint32_t d = 0; d < 3; d++) {
            EXPECT_EQ(KvuMockDevKeyCountForTest(DevName("/dev/kvsim-hash", static_cast<int>(d) + 2).c_str()),
                      expected[d])
                << "key:" << keys[i] << ", dev:" << d;
        }
    }
}

TEST_F(TestUnderFsKvu, MultiDeviceReadStatDeleteHitWriteDevice)
{
    MultiDevCtx m;
    ASSERT_TRUE(OpenMultiDev(m, "/dev/kvsim-rw0,/dev/kvsim-rw1"));

    std::vector<uint8_t> val(1000);
    FillPattern(val.data(), static_cast<uint32_t>(val.size()), 66);
    for (int i = 0; i < 50; i++) {
        std::string key = "kvu/rw/obj_" + std::to_string(i);
        ASSERT_EQ(kvu_put(m.ctx, key.c_str(), val.data(), static_cast<uint32_t>(val.size()), 1), BIO_OK)
            << "i:" << i;
    }
    /* 写入按哈希分散在两块设备 */
    EXPECT_GT(KvuMockDevKeyCountForTest("/dev/kvsim-rw0"), 0u);
    EXPECT_GT(KvuMockDevKeyCountForTest("/dev/kvsim-rw1"), 0u);

    /* 整读、部分读、查元数据均命中写入设备（选错设备即 BIO_NOT_EXISTS） */
    std::vector<uint8_t> out(val.size());
    std::vector<uint8_t> part(100);
    for (int i = 0; i < 50; i++) {
        std::string key = "kvu/rw/obj_" + std::to_string(i);
        ASSERT_EQ(kvu_get(m.ctx, key.c_str(), out.data(), static_cast<uint32_t>(out.size()), 0), BIO_OK)
            << "i:" << i;
        EXPECT_TRUE(CheckPattern(out.data(), static_cast<uint32_t>(out.size()), 66)) << "i:" << i;
        ASSERT_EQ(kvu_get(m.ctx, key.c_str(), part.data(), static_cast<uint32_t>(part.size()), 123), BIO_OK)
            << "i:" << i;
        EXPECT_EQ(memcmp(part.data(), val.data() + 123, part.size()), 0) << "i:" << i;
        uint64_t size = 0;
        uint64_t mtime = 0;
        ASSERT_EQ(kvu_stat(m.ctx, key.c_str(), &size, &mtime), BIO_OK) << "i:" << i;
        EXPECT_EQ(size, val.size()) << "i:" << i;
    }

    /* 删除同样命中写入设备；删净后两块设备均无残留 */
    for (int i = 0; i < 50; i++) {
        std::string key = "kvu/rw/obj_" + std::to_string(i);
        ASSERT_EQ(kvu_delete(m.ctx, key.c_str()), BIO_OK) << "i:" << i;
        EXPECT_EQ(kvu_delete(m.ctx, key.c_str()), BIO_NOT_EXISTS) << "i:" << i;
    }
    EXPECT_EQ(KvuMockDevKeyCountForTest("/dev/kvsim-rw0"), 0u);
    EXPECT_EQ(KvuMockDevKeyCountForTest("/dev/kvsim-rw1"), 0u);
}

TEST_F(TestUnderFsKvu, MultiDeviceListMergesAllDevices)
{
    MultiDevCtx m;
    ASSERT_TRUE(OpenMultiDev(m, "/dev/kvsim-list0,/dev/kvsim-list1,/dev/kvsim-list2"));

    std::vector<uint8_t> val(600);
    FillPattern(val.data(), 600, 67);
    uint64_t before = static_cast<uint64_t>(time(nullptr));
    for (int i = 0; i < 60; i++) {
        std::string key = "kvu/ml/p" + std::to_string(i);
        ASSERT_EQ(kvu_put(m.ctx, key.c_str(), val.data(), 600, 1), BIO_OK) << "i:" << i;
    }
    ASSERT_EQ(kvu_put(m.ctx, "kvu/other", val.data(), 600, 1), BIO_OK);
    for (int d = 0; d < 3; d++) {
        EXPECT_GT(KvuMockDevKeyCountForTest(DevName("/dev/kvsim-list", d).c_str()), 0u) << "dev:" << d;
    }

    /* 前缀枚举跨三块设备合并，元数据逐 key 补齐 */
    ListCollector c;
    ASSERT_EQ(kvu_list(m.ctx, "kvu/ml/p", CollectCb, &c), BIO_OK);
    EXPECT_EQ(c.items.size(), 60u);
    EXPECT_EQ(c.calls, 60u);
    for (const auto &item : c.items) {
        EXPECT_EQ(item.second.first, 600u);
        EXPECT_GE(item.second.second, before);
    }

    /* 空前缀 = 全部设备的数据对象 */
    ListCollector all;
    ASSERT_EQ(kvu_list(m.ctx, "", CollectCb, &all), BIO_OK);
    EXPECT_EQ(all.items.size(), 61u);

    /* 回调要求停止：立即结束，后续设备不再枚举（回调恰好被调用 10 次，而不是每台设备各 10 次） */
    ListCollector capped;
    capped.limit = 10;
    ASSERT_EQ(kvu_list(m.ctx, "kvu/ml/p", CollectCb, &capped), BIO_OK);
    EXPECT_EQ(capped.items.size(), 10u);
    EXPECT_EQ(capped.calls, 10u);
}

/* 某台设备枚举出错：返回 BIO_UFS_IOERR，此前已回调的结果保留，后续设备不再枚举，
 * 各路径均不残留迭代器 */
TEST_F(TestUnderFsKvu, MultiDeviceListStopsOnDeviceError)
{
    MultiDevCtx m;
    ASSERT_TRUE(OpenMultiDev(m, "/dev/kvsim-le0,/dev/kvsim-le1,/dev/kvsim-le2"));

    std::vector<uint8_t> val(64);
    FillPattern(val.data(), static_cast<uint32_t>(val.size()), 73);
    for (int i = 0; i < 60; i++) {
        std::string key = "kvu/le/k" + std::to_string(i);
        ASSERT_EQ(kvu_put(m.ctx, key.c_str(), val.data(), static_cast<uint32_t>(val.size()), 1), BIO_OK)
            << "i:" << i;
    }
    uint32_t keyCounts[3] = {0, 0, 0};
    for (int d = 0; d < 3; d++) {
        keyCounts[d] = KvuMockDevKeyCountForTest(DevName("/dev/kvsim-le", d).c_str());
        ASSERT_GT(keyCounts[d], 0u) << "dev:" << d; /* 三块设备均有数据 */
    }

    /* 基线：无故障时三块设备全部枚举 */
    ListCollector base;
    ASSERT_EQ(kvu_list(m.ctx, "", CollectCb, &base), BIO_OK);
    ASSERT_EQ(base.calls, 60u);
    EXPECT_EQ(KvuMockLiveIteratorsForTest(), 0u);

    /* 中间设备（1 号）的迭代器成功返回 1 条记录后出错：0 号设备的结果全部保留，
     * 1 号设备只回调 1 条，2 号设备不再枚举 */
    KvuMockFailIterNextForTest("/dev/kvsim-le1", 1);
    ListCollector mid;
    EXPECT_EQ(kvu_list(m.ctx, "", CollectCb, &mid), BIO_UFS_IOERR);
    EXPECT_EQ(mid.calls, keyCounts[0] + 1u);
    EXPECT_EQ(m.ctx->devs[0].stat.failOps.load(), 0u);
    EXPECT_EQ(m.ctx->devs[1].stat.failOps.load(), 1u);
    EXPECT_EQ(m.ctx->devs[2].stat.failOps.load(), 0u);
    EXPECT_EQ(KvuMockLiveIteratorsForTest(), 0u);

    /* 首台设备（0 号）创建迭代器即失败：没有任何回调，后续设备均不枚举 */
    KvuMockFailIterCreateForTest("/dev/kvsim-le0");
    ListCollector head;
    EXPECT_EQ(kvu_list(m.ctx, "", CollectCb, &head), BIO_UFS_IOERR);
    EXPECT_EQ(head.calls, 0u);
    EXPECT_EQ(m.ctx->devs[0].stat.failOps.load(), 1u);
    EXPECT_EQ(m.ctx->devs[1].stat.failOps.load(), 1u); /* 未被枚举，计数不变 */
    EXPECT_EQ(m.ctx->devs[2].stat.failOps.load(), 0u);
    EXPECT_EQ(KvuMockLiveIteratorsForTest(), 0u);
}

/* 枚举中某台设备的元数据查询出错：该设备的对象被跳过并计入设备错误，枚举不中断，
 * 其余设备的对象正常回调，返回 BIO_OK */
TEST_F(TestUnderFsKvu, MultiDeviceListSkipsObjectWhenStatFails)
{
    MultiDevCtx m;
    ASSERT_TRUE(OpenMultiDev(m, "/dev/kvsim-lm0,/dev/kvsim-lm1,/dev/kvsim-lm2"));

    std::vector<uint8_t> val(64);
    FillPattern(val.data(), static_cast<uint32_t>(val.size()), 74);
    for (int i = 0; i < 60; i++) {
        std::string key = "kvu/lm/k" + std::to_string(i);
        ASSERT_EQ(kvu_put(m.ctx, key.c_str(), val.data(), static_cast<uint32_t>(val.size()), 1), BIO_OK)
            << "i:" << i;
    }
    uint32_t keyCounts[3] = {0, 0, 0};
    for (int d = 0; d < 3; d++) {
        keyCounts[d] = KvuMockDevKeyCountForTest(DevName("/dev/kvsim-lm", d).c_str());
        ASSERT_GT(keyCounts[d], 0u) << "dev:" << d; /* 三块设备均有数据 */
    }
    const uint32_t badCount = keyCounts[1];

    KvuMockFailMetaForTest("/dev/kvsim-lm1");
    ListCollector c;
    EXPECT_EQ(kvu_list(m.ctx, "", CollectCb, &c), BIO_OK);
    /* 1 号设备的对象全部跳过，其余两块设备的对象全部回调 */
    EXPECT_EQ(c.calls, 60u - badCount);
    EXPECT_EQ(m.ctx->devs[0].stat.failOps.load(), 0u);
    EXPECT_EQ(m.ctx->devs[1].stat.failOps.load(), badCount);
    EXPECT_EQ(m.ctx->devs[2].stat.failOps.load(), 0u);
    EXPECT_EQ(KvuMockLiveIteratorsForTest(), 0u);
}

TEST_F(TestUnderFsKvu, MultiDeviceInitRejectsBadDeviceList)
{
    kvu_ctx_t *ctx = nullptr;
    kvu_params_t p = DefaultParams();
    const uint64_t opened = KvuMockOpenTotalForTest();
    /* 重复设备名 */
    p.device = "/dev/kvsim-dup,/dev/kvsim-dup";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    /* 空项：连续逗号、首逗号、尾逗号 */
    p.device = "/dev/kvsim-e0,,/dev/kvsim-e1";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    p.device = ",/dev/kvsim-e0";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    p.device = "/dev/kvsim-e0,";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    /* 条目含空白字符：逗号后带空格或制表符属常见笔误，不作为设备名的一部分静默接受 */
    p.device = "/dev/kvsim-e0, /dev/kvsim-e1";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    p.device = "/dev/kvsim-e0,\t/dev/kvsim-e1";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    /* 配置解析只去除值两端的空格：行尾的回车、制表符等会留在设备名里，同样被拒绝 */
    p.device = "/dev/kvsim-e0,\r/dev/kvsim-e1";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    p.device = "/dev/kvsim-e0,\v/dev/kvsim-e1,\f/dev/kvsim-e2";
    EXPECT_EQ(kvu_init(&p, &ctx), BIO_INVALID_PARAM);
    EXPECT_EQ(ctx, nullptr);
    /* 被拒绝的列表在整体校验阶段即返回，未打开任何设备（累计打开次数不变） */
    EXPECT_EQ(KvuMockOpenTotalForTest(), opened);
}

TEST_F(TestUnderFsKvu, MultiDeviceOpenFailureRollsBackOpenedDevices)
{
    const uint64_t opened = KvuMockOpenTotalForTest();
    KvuMockFailOpenForTest("/dev/kvsim-bad");
    MultiDevCtx m;
    kvu_params_t p = DefaultParams();
    p.device = "/dev/kvsim-rb0,/dev/kvsim-bad,/dev/kvsim-rb2";
    EXPECT_EQ(kvu_init(&p, &m.ctx), BIO_UFS_IOERR);
    EXPECT_EQ(m.ctx, nullptr);
    /* 此前的设备（0 号）成功打开一次后被关闭；失败的设备与其后的设备均未打开 */
    EXPECT_EQ(KvuMockOpenTotalForTest(), opened + 1);
    /* 已打开的第一块设备被关闭，未打开的设备不残留引用 */
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-rb0"), 0u);
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-bad"), 0u);
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-rb2"), 0u);

    /* 回滚后设备可重新打开并正常使用 */
    p.device = "/dev/kvsim-rb0,/dev/kvsim-rb2";
    ASSERT_EQ(kvu_init(&p, &m.ctx), BIO_OK);
    EXPECT_EQ(KvuMockOpenTotalForTest(), opened + 3);
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-rb0"), 1u);
    uint8_t val[32];
    FillPattern(val, sizeof(val), 69);
    ASSERT_EQ(kvu_put(m.ctx, "kvu/rb/key", val, sizeof(val), 1), BIO_OK);
    uint8_t out[32];
    ASSERT_EQ(kvu_get(m.ctx, "kvu/rb/key", out, sizeof(out), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out, sizeof(out), 69));
    kvu_stop(m.ctx);
    m.ctx = nullptr;
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-rb0"), 0u);
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-rb2"), 0u);
}

/* 中间设备的 key 上限不足：初始化失败，此前的设备与该设备本身一并关闭，其后的设备不再打开 */
TEST_F(TestUnderFsKvu, MultiDeviceCapabilityFailureRollsBackOpenedDevices)
{
    const uint64_t opened = KvuMockOpenTotalForTest();
    KvuMockSetMaxKeyLenForTest("/dev/kvsim-low", 64);
    MultiDevCtx m;
    kvu_params_t p = DefaultParams();
    p.device = "/dev/kvsim-cb0,/dev/kvsim-low,/dev/kvsim-cb2";
    EXPECT_EQ(kvu_init(&p, &m.ctx), BIO_UFS_IOERR);
    EXPECT_EQ(m.ctx, nullptr);
    /* 0 号设备与能力不足的设备各成功打开一次，随后均被关闭；2 号设备未被打开 */
    EXPECT_EQ(KvuMockOpenTotalForTest(), opened + 2);
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-cb0"), 0u);
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-low"), 0u);
    EXPECT_EQ(KvuMockDevOpenRefsForTest("/dev/kvsim-cb2"), 0u);

    /* 设备能力恢复后可重新打开并正常使用 */
    KvuMockClearFaultsForTest();
    ASSERT_EQ(kvu_init(&p, &m.ctx), BIO_OK);
    ASSERT_EQ(m.ctx->devCount, 3u);
    uint8_t val[32];
    uint8_t out[32];
    FillPattern(val, sizeof(val), 75);
    ASSERT_EQ(kvu_put(m.ctx, "kvu/cb/key", val, sizeof(val), 1), BIO_OK);
    ASSERT_EQ(kvu_get(m.ctx, "kvu/cb/key", out, sizeof(out), 0), BIO_OK);
    EXPECT_TRUE(CheckPattern(out, sizeof(out), 75));
}

TEST_F(TestUnderFsKvu, MultiDevicePerDeviceLoadCounters)
{
    MultiDevCtx m;
    ASSERT_TRUE(OpenMultiDev(m, "/dev/kvsim-st0,/dev/kvsim-st1,/dev/kvsim-st2"));
    ASSERT_EQ(m.ctx->devCount, 3u);

    uint8_t val[512];
    uint8_t out[512];
    FillPattern(val, sizeof(val), 70);
    for (int i = 0; i < 30; i++) {
        std::string key = "kvu/st/k" + std::to_string(i);
        ASSERT_EQ(kvu_put(m.ctx, key.c_str(), val, sizeof(val), 1), BIO_OK) << "i:" << i;
        ASSERT_EQ(kvu_get(m.ctx, key.c_str(), out, sizeof(out), 0), BIO_OK) << "i:" << i;
    }
    /* 缺键读不是设备故障 */
    EXPECT_EQ(kvu_get(m.ctx, "kvu/st/missing", out, sizeof(out), 0), BIO_NOT_EXISTS);

    /* 各设备计数之和等于实际读写量；每个 key 一写一读且落在同一设备，故各设备读写次数相等 */
    uint64_t storeOps = 0;
    uint64_t storeBytes = 0;
    uint64_t retrieveOps = 0;
    uint64_t retrieveBytes = 0;
    uint64_t failOps = 0;
    uint32_t usedDevs = 0;
    for (uint32_t d = 0; d < m.ctx->devCount; d++) {
        const KvuDevStat &st = m.ctx->devs[d].stat;
        uint64_t puts = st.storeOps.load();
        EXPECT_EQ(puts, st.retrieveOps.load()) << "dev:" << d;
        if (puts > 0) {
            usedDevs++;
        }
        storeOps += puts;
        storeBytes += st.storeBytes.load();
        retrieveOps += st.retrieveOps.load();
        retrieveBytes += st.retrieveBytes.load();
        failOps += st.failOps.load();
    }
    EXPECT_EQ(storeOps, 30u);
    EXPECT_EQ(storeBytes, 30u * sizeof(val));
    EXPECT_EQ(retrieveOps, 30u);
    EXPECT_EQ(retrieveBytes, 30u * sizeof(out));
    EXPECT_EQ(failOps, 0u);
    EXPECT_EQ(usedDevs, 3u);
}

/* KvuSystem 以多设备配置初始化：配置串原样传入 kvu 层，跨设备写入、枚举与读回全链路 */
TEST_F(TestUnderFsKvu, KvuSystemMultiDevice)
{
    BioConfig::UnderFsConfig conf;
    conf.underFsType = "kvu";
    conf.kvuConfig.device = "/dev/kvsim-sys0,/dev/kvsim-sys1";
    conf.kvuConfig.keyspace = "ubsio";
    UnderFsConfig::Initialize(conf);

    KvuSystem sys;
    ASSERT_EQ(sys.Init(), BIO_OK);

    std::vector<uint8_t> val(4096);
    FillPattern(val.data(), static_cast<uint32_t>(val.size()), 71);
    for (int i = 0; i < 50; i++) {
        std::string key = "kvumd/obj_" + std::to_string(i);
        ASSERT_EQ(sys.Put(key.c_str(), reinterpret_cast<const char *>(val.data()), val.size()), BIO_OK) << "i:" << i;
    }
    /* 两块设备均承载数据 */
    EXPECT_GT(KvuMockDevKeyCountForTest("/dev/kvsim-sys0"), 0u);
    EXPECT_GT(KvuMockDevKeyCountForTest("/dev/kvsim-sys1"), 0u);

    /* 跨设备枚举完整，读回内容一致 */
    std::unordered_map<std::string, FileSystem::ObjStat> listing;
    ASSERT_EQ(sys.List("kvumd/", listing), BIO_OK);
    EXPECT_EQ(listing.size(), 50u);
    std::vector<uint8_t> out(val.size());
    for (const auto &item : listing) {
        ASSERT_EQ(sys.Get(item.first.c_str(), reinterpret_cast<char *>(out.data()), out.size(), 0), BIO_OK);
        EXPECT_TRUE(CheckPattern(out.data(), static_cast<uint32_t>(out.size()), 71));
    }
    sys.Stop();
}

/* 只写一个设备名时与多设备改造前一致：设备数为 1，全部 key 落在该设备 */
TEST_F(TestUnderFsKvu, SingleDeviceConfigKeepsAllKeysOnOneDevice)
{
    ASSERT_EQ(mCtx->devCount, 1u);
    uint8_t val[32];
    FillPattern(val, sizeof(val), 72);
    for (int i = 0; i < 50; i++) {
        std::string key = "kvu/single/k" + std::to_string(i);
        ASSERT_EQ(kvu_put(mCtx, key.c_str(), val, sizeof(val), 1), BIO_OK) << "i:" << i;
    }
    EXPECT_EQ(KvuMockDevKeyCountForTest("/dev/kvsim"), 50u);
}
