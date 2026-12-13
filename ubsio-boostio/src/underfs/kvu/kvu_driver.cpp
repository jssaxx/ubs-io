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

/*
 * kvu 真实设备层（产品构建，非 DEBUG_UT）：dlopen libkvapi_sim，dlsym 16 个 SNIA 符号
 * + 第 17 个 sim 私有符号（kvsim_get_kvp_meta，可选），把设备级调用
 * 适配为 KvuDevOps 抽象。UT 构建下本文件不参与编译，
 * 由测试树 kvu_mock.cpp（test/llt/unit-tests/underfs/）提供同一设备抽象的内存实现。
 */

#ifndef DEBUG_UT

#include "kvu_internal.h"

#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

#include "bio_log.h"

namespace ock {
namespace bio {
namespace kvu {
namespace {
constexpr const char *KVU_DEFAULT_LIB = "libkvapi_sim.so"; /* 唯一交付载体（虚拟对象存储） */

/* dlsym 函数指针类型（与 kvu_snia.h 原型一致） */
using OpenDeviceFn = kvs_result_t (*)(const char *, kvs_device_handle_t *);
using CloseDeviceFn = kvs_result_t (*)(kvs_device_handle_t);
using GetDeviceInfoFn = kvs_result_t (*)(kvs_device_handle_t, kvs_device_info_t *);
using GetMaxValueLenFn = kvs_result_t (*)(kvs_device_handle_t, uint32_t *);
using CreateKeySpaceFn = kvs_result_t (*)(kvs_device_handle_t, const char *, uint16_t, void *, void *);
using OpenKeySpaceFn = kvs_result_t (*)(kvs_device_handle_t, const char *, uint16_t,
                                        kvs_key_space_handle_t *, void *, void *);
using CloseKeySpaceFn = kvs_result_t (*)(kvs_device_handle_t, kvs_key_space_handle_t, void *, void *);
using StoreKvpFn = kvs_result_t (*)(kvs_device_handle_t, kvs_key_space_handle_t, const kvs_key_t *,
                                    const kvs_value_t *, const kvs_option_store_t *, void *, void *);
using RetrieveKvpFn = kvs_result_t (*)(kvs_device_handle_t, kvs_key_space_handle_t, const kvs_key_t *,
                                      kvs_value_t *, const kvs_option_retrieve_t *, void *, void *);
using DeleteKvpFn = kvs_result_t (*)(kvs_device_handle_t, kvs_key_space_handle_t, const kvs_key_t *,
                                     const kvs_option_delete_t *, void *, void *);
using CreateIterFn = kvs_result_t (*)(kvs_device_handle_t, kvs_key_space_handle_t, const kvs_key_t *,
                                      const kvs_option_iter_create_t *, kvs_iterator_handle_t *,
                                      void *, void *);
using IterNextFn = kvs_result_t (*)(kvs_device_handle_t, kvs_iterator_handle_t, kvs_key_t *,
                                    kvs_value_t *, const kvs_option_iter_next_t *, uint32_t *,
                                    void *, void *);
using DeleteIterFn = kvs_result_t (*)(kvs_device_handle_t, kvs_iterator_handle_t, void *, void *);
using GetMetaFn = kvs_result_t (*)(kvs_device_handle_t, kvs_key_space_handle_t, const kvs_key_t *,
                                    kvsim_kvp_meta_t *);
using KvsMallocFn = void *(*)(size_t, size_t, const char *);
using KvsZallocFn = void *(*)(size_t, size_t, const char *);
using KvsFreeFn = void (*)(void *, const char *);

/* 设备操作符号集合：进程内共享（同一 kvu 进程只加载一份 libkvapi） */
struct KvsSym {
    void *lib{nullptr};
    OpenDeviceFn openDevice{nullptr};
    CloseDeviceFn closeDevice{nullptr};
    GetDeviceInfoFn getDeviceInfo{nullptr};
    GetMaxValueLenFn getMaxValueLen{nullptr};
    CreateKeySpaceFn createKeySpace{nullptr};
    OpenKeySpaceFn openKeySpace{nullptr};
    CloseKeySpaceFn closeKeySpace{nullptr};
    StoreKvpFn storeKvp{nullptr};
    RetrieveKvpFn retrieveKvp{nullptr};
    DeleteKvpFn deleteKvp{nullptr};
    CreateIterFn createIter{nullptr};
    IterNextFn iterNext{nullptr};
    DeleteIterFn deleteIter{nullptr};
    GetMetaFn getMeta{nullptr}; /* 第 17 符号（sim 私有，可选：缺失时元数据查询报错） */
    KvsMallocFn kvsMalloc{nullptr};
    KvsZallocFn kvsZalloc{nullptr};
    KvsFreeFn kvsFree{nullptr};
    uint32_t refCnt{0};
};

KvsSym gKvs; /* 单进程单库实例（kvu_init/stop 串行调用） */

/* SNIA 返回码 → BResult 映射表 */
inline BResult MapKvsResult(kvs_result_t r)
{
    switch (r) {
        case KVS_SUCCESS:
            return BIO_OK;
        case KVS_ERR_KEY_NOT_EXIST:
            return BIO_NOT_EXISTS;
        case KVS_ERR_KEY_LEN_INVALID:
        case KVS_ERR_VALUE_OFFSET_INVALID:
            return BIO_INVALID_PARAM;
        case KVS_ERR_VALUE_LEN_INVALID:
            /* 值长超设备能力：调用方无法预知设备 max_value_len，属载体能力/配置错位而非
             * 参数错误，按 IO 错误上报（与 L1 mock 设备层返回码一致） */
            return BIO_UFS_IOERR;
        case KVS_ERR_MALLOC_FAIL:
            return BIO_ALLOC_FAIL;
        default:
            /* KVS_ERR_DEV_NOT_EXIST / KVS_ERR_SYS_IO / KVS_ERR_KS_CAPACITY / KVS_ERR_ITERATOR_* 等 */
            return BIO_UFS_IOERR;
    }
}

void *DevMalloc(size_t size)
{
    return gKvs.kvsZalloc(size, 4096, __FILE__); /* 对齐分配 bounce buffer */
}

void DevFree(void *ptr)
{
    gKvs.kvsFree(ptr, __FILE__);
}

int DevStore(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, const uint8_t *val,
             uint32_t valLen)
{
    kvs_key_t k;
    k.key = const_cast<uint8_t *>(key);
    k.length = static_cast<uint16_t>(keyLen);
    kvs_value_t v;
    v.value = const_cast<uint8_t *>(val);
    v.length = valLen;
    v.offset = 0;
    kvs_option_store_t opt;
    opt.stg = KVS_STORE_POST; /* upsert（仅默认选项） */
    /* 设备缓冲须 4096 对齐：调用方（kvu_store）已用 DevMalloc 分配；防御非对齐时中转 */
    if (val != nullptr && (reinterpret_cast<uintptr_t>(val) % 4096) != 0) {
        uint8_t *bounce = static_cast<uint8_t *>(DevMalloc(valLen));
        if (bounce == nullptr) {
            return BIO_ALLOC_FAIL;
        }
        memcpy(bounce, val, valLen);
        v.value = bounce;
        kvs_result_t r = gKvs.storeKvp(static_cast<kvs_device_handle_t>(dev),
                                       static_cast<kvs_key_space_handle_t>(ks), &k, &v, &opt, nullptr,
                                       nullptr);
        DevFree(bounce);
        return MapKvsResult(r);
    }
    kvs_result_t r = gKvs.storeKvp(static_cast<kvs_device_handle_t>(dev),
                                   static_cast<kvs_key_space_handle_t>(ks), &k, &v, &opt, nullptr,
                                   nullptr);
    return MapKvsResult(r);
}

int DevRetrieve(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, uint8_t *buf,
                uint32_t bufCap, uint32_t *outLen, uint64_t off)
{
    if ((off % KVU_SNIA_ALIGN) != 0) { /* kvu_store 已对齐下沉，防御双重保险 */
        return BIO_INVALID_PARAM;
    }
    kvs_key_t k;
    k.key = const_cast<uint8_t *>(key);
    k.length = static_cast<uint16_t>(keyLen);
    kvs_value_t v;
    v.value = buf;
    v.length = bufCap;
    v.offset = static_cast<uint32_t>(off);
    kvs_option_retrieve_t opt;
    opt.rsv = 0;
    uint8_t *bounce = nullptr;
    if ((reinterpret_cast<uintptr_t>(buf) % 4096) != 0) {
        bounce = static_cast<uint8_t *>(DevMalloc(bufCap));
        if (bounce == nullptr) {
            return BIO_ALLOC_FAIL;
        }
        v.value = bounce;
    }
    kvs_result_t r = gKvs.retrieveKvp(static_cast<kvs_device_handle_t>(dev),
                                      static_cast<kvs_key_space_handle_t>(ks), &k, &v, &opt, nullptr,
                                      nullptr);
    if (r == KVS_SUCCESS) {
        *outLen = v.length;
        if (bounce != nullptr) {
            memcpy(buf, bounce, v.length);
        }
    }
    if (bounce != nullptr) {
        DevFree(bounce);
    }
    return MapKvsResult(r);
}

int DevDelete(void *dev, void *ks, const uint8_t *key, uint32_t keyLen)
{
    kvs_key_t k;
    k.key = const_cast<uint8_t *>(key);
    k.length = static_cast<uint16_t>(keyLen);
    kvs_option_delete_t opt;
    opt.kvs_delete_error = 1; /* 缺键报错 → BIO_NOT_EXISTS，对齐 Ceph 语义 */
    kvs_result_t r = gKvs.deleteKvp(static_cast<kvs_device_handle_t>(dev),
                                    static_cast<kvs_key_space_handle_t>(ks), &k, &opt, nullptr,
                                    nullptr);
    return MapKvsResult(r);
}

int DevIterCreate(void *dev, void *ks, void **iter)
{
    kvs_option_iter_create_t opt;
    opt.keylen_fixed = 0; /* [uint32 klen][key] 格式（蓝本行为） */
    kvs_iterator_handle_t h = 0;
    kvs_result_t r = gKvs.createIter(static_cast<kvs_device_handle_t>(dev),
                                     static_cast<kvs_key_space_handle_t>(ks), nullptr, &opt, &h,
                                     nullptr, nullptr);
    if (r != KVS_SUCCESS) {
        return MapKvsResult(r); /* 真机拒绝零掩码时需 256 掩码轮扫适配，sim 载体不受影响 */
    }
    *iter = reinterpret_cast<void *>(static_cast<uintptr_t>(h));
    return BIO_OK;
}

int DevIterNext(void *dev, void *iter, uint8_t *keyBuf, uint32_t keyBufCap, uint32_t *keyLen)
{
    kvs_key_t k;
    k.key = keyBuf;
    k.length = static_cast<uint16_t>(keyBufCap);
    kvs_option_iter_next_t opt;
    opt.rsv = 0;
    uint32_t numEntries = 0;
    kvs_result_t r = gKvs.iterNext(static_cast<kvs_device_handle_t>(dev),
                                   static_cast<kvs_iterator_handle_t>(
                                       reinterpret_cast<uintptr_t>(iter)),
                                   &k, nullptr, &opt, &numEntries, nullptr, nullptr);
    if (r == KVS_SUCCESS && numEntries == 0) {
        return BIO_NOT_EXISTS; /* 枚举结束（自洽 ABI：sim/driver 一致） */
    }
    if (r == KVS_SUCCESS) {
        *keyLen = numEntries; /* sim/driver 约定：numEntries 承载缓冲内字节数 */
    }
    return MapKvsResult(r);
}

int DevIterDestroy(void *dev, void *iter)
{
    kvs_result_t r = gKvs.deleteIter(static_cast<kvs_device_handle_t>(dev),
                                     static_cast<kvs_iterator_handle_t>(
                                         reinterpret_cast<uintptr_t>(iter)),
                                     nullptr, nullptr);
    return MapKvsResult(r);
}

/* 对象元数据（第 17 符号 kvsim_get_kvp_meta）：载体缺失该符号时显式报错，
 * 数据面四方法不受影响（降级语义） */
int DevGetMeta(void *dev, void *ks, const uint8_t *key, uint32_t keyLen, uint64_t *size,
               uint64_t *mtime)
{
    if (gKvs.getMeta == nullptr) {
        LOG_ERROR("kvu get meta unsupported: lib has no kvsim_get_kvp_meta.");
        return BIO_UFS_IOERR;
    }
    kvs_key_t k;
    k.key = const_cast<uint8_t *>(key);
    k.length = static_cast<uint16_t>(keyLen);
    kvsim_kvp_meta_t meta;
    kvs_result_t r = gKvs.getMeta(static_cast<kvs_device_handle_t>(dev),
                                  static_cast<kvs_key_space_handle_t>(ks), &k, &meta);
    if (r == KVS_SUCCESS) {
        *size = meta.value_len;
        *mtime = meta.mtime;
    }
    return MapKvsResult(r);
}

const KvuDevOps gKvuDevOps = {DevStore, DevRetrieve, DevDelete, DevIterCreate, DevIterNext,
                              DevIterDestroy, DevGetMeta, DevMalloc, DevFree};

void *LoadSym(const char *name)
{
    void *sym = dlsym(gKvs.lib, name);
    if (sym == nullptr) {
        LOG_ERROR("kvu dlsym failed, symbol:" << name << ", error:" << dlerror() << ".");
    }
    return sym;
}

} // namespace

BResult KvuDevOpenReal(const kvu_params_t *p, const char *device, KvuDevHdl *hdl)
{
    /* 多设备：本函数每次打开一块设备（device 为单个设备 URI），kvu_init 按设备列表逐块调用；
     * 载体库与符号表进程内共享（只加载一份），设备句柄与 keyspace 句柄各自独立。
     * 1. dlopen（路径来自配置并经 realpath 校验，对齐 LoadHdfsLibrary） */
    if (gKvs.lib == nullptr) {
        std::string libPath = (p->libPath != nullptr && p->libPath[0] != '\0') ? p->libPath : KVU_DEFAULT_LIB;
        if (libPath[0] == '/') {
            char *canonical = realpath(libPath.c_str(), nullptr);
            if (canonical == nullptr) {
                LOG_ERROR("kvu lib not exist, path:" << libPath << ".");
                return BIO_NOT_EXISTS;
            }
            gKvs.lib = dlopen(canonical, RTLD_NOW);
            free(canonical);
        } else {
            gKvs.lib = dlopen(libPath.c_str(), RTLD_NOW); /* 按系统搜索路径解析 */
        }
        if (gKvs.lib == nullptr) {
            LOG_ERROR("kvu dlopen failed, path:" << libPath << ", error:" << dlerror() << ".");
            return BIO_UFS_IOERR;
        }

        /* 2. dlsym 16 符号（kvs_malloc 宏底层符号 _kvs_*） */
        if ((gKvs.openDevice = reinterpret_cast<OpenDeviceFn>(LoadSym("kvs_open_device"))) == nullptr ||
            (gKvs.closeDevice = reinterpret_cast<CloseDeviceFn>(LoadSym("kvs_close_device"))) == nullptr ||
            (gKvs.getDeviceInfo = reinterpret_cast<GetDeviceInfoFn>(LoadSym("kvs_get_device_info"))) == nullptr ||
            (gKvs.getMaxValueLen = reinterpret_cast<GetMaxValueLenFn>(LoadSym("kvs_get_max_value_length"))) == nullptr ||
            (gKvs.createKeySpace = reinterpret_cast<CreateKeySpaceFn>(LoadSym("kvs_create_key_space"))) == nullptr ||
            (gKvs.openKeySpace = reinterpret_cast<OpenKeySpaceFn>(LoadSym("kvs_open_key_space"))) == nullptr ||
            (gKvs.closeKeySpace = reinterpret_cast<CloseKeySpaceFn>(LoadSym("kvs_close_key_space"))) == nullptr ||
            (gKvs.storeKvp = reinterpret_cast<StoreKvpFn>(LoadSym("kvs_store_kvp"))) == nullptr ||
            (gKvs.retrieveKvp = reinterpret_cast<RetrieveKvpFn>(LoadSym("kvs_retrieve_kvp"))) == nullptr ||
            (gKvs.deleteKvp = reinterpret_cast<DeleteKvpFn>(LoadSym("kvs_delete_kvp"))) == nullptr ||
            (gKvs.createIter = reinterpret_cast<CreateIterFn>(LoadSym("kvs_create_iterator"))) == nullptr ||
            (gKvs.iterNext = reinterpret_cast<IterNextFn>(LoadSym("kvs_iterate_next"))) == nullptr ||
            (gKvs.deleteIter = reinterpret_cast<DeleteIterFn>(LoadSym("kvs_delete_iterator"))) == nullptr ||
            (gKvs.kvsMalloc = reinterpret_cast<KvsMallocFn>(LoadSym("_kvs_malloc"))) == nullptr ||
            (gKvs.kvsZalloc = reinterpret_cast<KvsZallocFn>(LoadSym("_kvs_zalloc"))) == nullptr ||
            (gKvs.kvsFree = reinterpret_cast<KvsFreeFn>(LoadSym("_kvs_free"))) == nullptr) {
            dlclose(gKvs.lib);
            gKvs.lib = nullptr;
            return BIO_UFS_IOERR;
        }

        /* 第 17 符号（sim 私有，可选）：缺失不致命——仅 kvu_stat/kvu_list 的
         * 元数据查询报 BIO_UFS_IOERR，数据面四方法不受影响 */
        gKvs.getMeta = reinterpret_cast<GetMetaFn>(dlsym(gKvs.lib, "kvsim_get_kvp_meta"));
        if (gKvs.getMeta == nullptr) {
            LOG_WARN("kvu optional symbol missing: kvsim_get_kvp_meta (meta queries will fail).");
        }
    }
    gKvs.refCnt++;

    /* 3. 打开设备 + 能力查询 */
    kvs_device_handle_t dev = nullptr;
    kvs_result_t r = gKvs.openDevice(device, &dev);
    if (r != KVS_SUCCESS) {
        LOG_ERROR("kvu open device failed, device:" << device << ", ret:" << r << ".");
        gKvs.refCnt--;
        return BIO_UFS_IOERR;
    }
    kvs_device_info_t info;
    memset(&info, 0, sizeof(info));
    r = gKvs.getDeviceInfo(dev, &info);
    if (r != KVS_SUCCESS) {
        LOG_ERROR("kvu get device info failed, ret:" << r << ".");
        gKvs.closeDevice(dev);
        gKvs.refCnt--;
        return BIO_UFS_IOERR;
    }
    uint32_t maxValLen = 0;
    r = gKvs.getMaxValueLen(dev, &maxValLen);
    if (r != KVS_SUCCESS || maxValLen == 0) {
        LOG_ERROR("kvu get max value length failed, ret:" << r << ".");
        gKvs.closeDevice(dev);
        gKvs.refCnt--;
        return BIO_UFS_IOERR;
    }

    /* 4. keyspace 保证：create（容忍已存在）→ open（禁止 delete_key_space） */
    uint16_t ksLen = static_cast<uint16_t>(strlen(p->keyspace));
    r = gKvs.createKeySpace(dev, p->keyspace, ksLen, nullptr, nullptr);
    if (r != KVS_SUCCESS && r != KVS_ERR_KS_EXIST) {
        LOG_ERROR("kvu create keyspace failed, ret:" << r << ".");
        gKvs.closeDevice(dev);
        gKvs.refCnt--;
        return BIO_UFS_IOERR;
    }
    kvs_key_space_handle_t ks = nullptr;
    r = gKvs.openKeySpace(dev, p->keyspace, ksLen, &ks, nullptr, nullptr);
    if (r != KVS_SUCCESS || ks == nullptr) {
        LOG_ERROR("kvu open keyspace failed, ret:" << r << ".");
        gKvs.closeDevice(dev);
        gKvs.refCnt--;
        return BIO_UFS_IOERR;
    }

    hdl->dev = dev;
    hdl->ks = ks;
    hdl->ops = &gKvuDevOps;
    hdl->maxValLen = maxValLen;
    hdl->maxKeyLen = info.maxKeyLen != 0 ? info.maxKeyLen : KVS_KEY_MAX_LEN;
    return BIO_OK;
}

void KvuDevCloseReal(KvuDevHdl *hdl)
{
    if (hdl == nullptr || hdl->dev == nullptr) {
        return;
    }
    if (hdl->ks != nullptr) {
        (void)gKvs.closeKeySpace(static_cast<kvs_device_handle_t>(hdl->dev),
                                 static_cast<kvs_key_space_handle_t>(hdl->ks), nullptr, nullptr);
        hdl->ks = nullptr;
    }
    (void)gKvs.closeDevice(static_cast<kvs_device_handle_t>(hdl->dev));
    hdl->dev = nullptr;
    if (gKvs.refCnt > 0) {
        gKvs.refCnt--;
    }
}
} // namespace kvu
} // namespace bio
} // namespace ock

#endif // !DEBUG_UT
