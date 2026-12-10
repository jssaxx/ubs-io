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

#include "bdm_core.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "bdm_common.h"
#include "bdm_disk.h"
#include "bdm_obj.h"
#include "securec.h"

#if defined(__aarch64__) || defined(__arm__)
#include "kunpeng_cpu_checker.h"
#else
#include "cpu_vendor_checker.h"
#endif

#define CHUNK_ID_TO_BDMID(chunkId) (((chunkId) >> 48UL) & 0xFFFF)
#define ENCODE_CHUNK_ID(chunkId, bdmId) ((((uint64_t)(bdmId)&0xFFFF) << 48UL) | ((chunkId)&0xFFFFFFFFFFFF))
#define DENCODE_CHUNK_ID(chunkId) ((chunkId)&0xFFFFFFFFFFFF)

uint32_t g_bdmInit = 0UL;
uint32_t g_bdmStart = 0UL;
uint32_t g_bdmDiskCount = 0UL;
static uint32_t g_bdmDiskMaxId = 0UL;
static uint32_t g_bdmDiskHeadPad = 0UL;
static uint32_t g_bdmVirtualSlotIndex = 0UL;
static uint32_t g_bdmVirtualSlotCount = 0UL;

static uint32_t BdmBuildDiskHeadPad(uint32_t isStandalone, uint32_t deviceId)
{
    if (isStandalone == 0) {
        return 0;
    }
    return BDM_DISK_HEAD_STANDALONE_MAGIC | (deviceId & BDM_DISK_HEAD_SLOT_INDEX_MASK);
}

static uint32_t BdmBuildVirtualDiskHeadPad(uint32_t slotIndex, uint32_t slotCount)
{
    return (BDM_DISK_HEAD_VIRTUAL_LAYOUT_VERSION << BDM_DISK_HEAD_LAYOUT_VERSION_SHIFT) |
           ((slotCount << BDM_DISK_HEAD_SLOT_COUNT_SHIFT) & BDM_DISK_HEAD_SLOT_COUNT_MASK) |
           BDM_DISK_HEAD_STANDALONE_MAGIC | (slotIndex & BDM_DISK_HEAD_SLOT_INDEX_MASK);
}

void BdmSetDiskStartupInfo(uint32_t isStandalone, uint32_t deviceId)
{
    g_bdmDiskHeadPad = BdmBuildDiskHeadPad(isStandalone, deviceId);
    BDM_LOGINFO(0, "Set bdm disk startup info, standalone(%u), deviceId(%u).", isStandalone, deviceId);
}

static int32_t BdmAllocImpl(uint32_t bdmId, uint64_t bucketId, uint64_t bucketOffset, uint64_t len, uint64_t *chunkId,
                            bool zeroed)
{
    if (UNLIKELY(len > BDM_MAX_CHUNK_LENGTH)) {
        BDM_LOGERROR(0, "bdm alloc len(%llu) is invalid.", len);
        return BDM_CODE_INVALID_PARAM;
    }
    if (UNLIKELY(chunkId == NULL)) {
        return BDM_CODE_ERR;
    }

    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    int32_t (*alloc)(uintptr_t, uint64_t, uint64_t, uint64_t, uint64_t *) = zeroed ? bdm->ops.allocZeroed :
                                                                                     bdm->ops.alloc;
    if (UNLIKELY(alloc == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register alloc function.");
        return BDM_CODE_ERR;
    }

    int32_t ret = alloc((uintptr_t)bdm, bucketId, bucketOffset, len, chunkId);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Alloc failed, bdm id(%u) len(%lu) ret(%d).", bdmId, len, ret);
        return ret;
    }

    *chunkId = ENCODE_CHUNK_ID(*chunkId, bdmId);
    BDM_LOGDEBUG(0, "Alloc success, chunkId(%lu) bucketId(%lu) bucketOffset(%lu).", *chunkId, bucketId, bucketOffset);
    return BDM_CODE_OK;
}

int32_t BdmAlloc(uint32_t bdmId, uint64_t bucketId, uint64_t bucketOffset, uint64_t len, uint64_t *chunkId)
{
    return BdmAllocImpl(bdmId, bucketId, bucketOffset, len, chunkId, false);
}

int32_t BdmAllocZeroed(uint32_t bdmId, uint64_t bucketId, uint64_t bucketOffset, uint64_t len, uint64_t *chunkId)
{
    return BdmAllocImpl(bdmId, bucketId, bucketOffset, len, chunkId, true);
}

int32_t BdmFree(uint32_t bdmId, uint64_t len, uint64_t chunkId)
{
    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.free == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register free function.");
        return BDM_CODE_ERR;
    }

    uint64_t decodeChunkId = DENCODE_CHUNK_ID(chunkId);
    int32_t ret = bdm->ops.free((uintptr_t)bdm, len, decodeChunkId);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Free failed, bdm id(%u) len(%lu) ret(%d).", bdmId, len, ret);
        return ret;
    }

    BDM_LOGDEBUG(0, "Free success, chunkId(%lu).", decodeChunkId);
    return BDM_CODE_OK;
}

int32_t BdmParseChunkId(uint64_t chunkId, uint64_t *offset, char *path)
{
    uint32_t bdmId = CHUNK_ID_TO_BDMID(chunkId);
    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.parseChunkId == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register.");
        return BDM_CODE_ERR;
    }

    uint64_t decodeChunkId = DENCODE_CHUNK_ID(chunkId);
    int32_t ret = bdm->ops.parseChunkId((uintptr_t)bdm, decodeChunkId, offset, path);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "parse chunkId failed, bdm id(%u) ret(%d).", bdmId, ret);
        return ret;
    }
    return BDM_CODE_OK;
}

int32_t BdmRead(uint64_t chunkId, uint64_t offset, void *buf, uint64_t len)
{
    if (UNLIKELY(len == 0 || len > BDM_MAX_CHUNK_LENGTH || offset > BDM_MAX_CHUNK_LENGTH ||
                 len + offset > BDM_MAX_CHUNK_LENGTH)) {
        BDM_LOGERROR(0, "read invalid, length(%llu) offset(%llu).", len, offset);
        return BDM_CODE_INVALID_PARAM;
    }

    if (UNLIKELY(buf == NULL)) {
        return BDM_CODE_ERR;
    }

    uint32_t bdmId = CHUNK_ID_TO_BDMID(chunkId);
    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.read == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register read function.");
        return BDM_CODE_ERR;
    }

    uint64_t decodeChunkId = DENCODE_CHUNK_ID(chunkId);
    int32_t ret = bdm->ops.read((uintptr_t)bdm, decodeChunkId, offset, buf, len);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Read failed, bdm id(%u) len(%lu) ret(%d).", bdmId, len, ret);
        return ret;
    }
    return BDM_CODE_OK;
}

int32_t BdmWrite(uint64_t chunkId, uint64_t offset, void *buf, uint64_t len)
{
    if (UNLIKELY(len == 0 || len > BDM_MAX_CHUNK_LENGTH || offset > BDM_MAX_CHUNK_LENGTH ||
                 len + offset > BDM_MAX_CHUNK_LENGTH)) {
        BDM_LOGERROR(0, "write invalid  length(%llu), offset(%llu).", len, offset);
        return BDM_CODE_INVALID_PARAM;
    }

    if (UNLIKELY(buf == NULL)) {
        return BDM_CODE_ERR;
    }

    uint32_t bdmId = CHUNK_ID_TO_BDMID(chunkId);
    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.write == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register write function.");
        return BDM_CODE_ERR;
    }

    uint64_t decodeChunkId = DENCODE_CHUNK_ID(chunkId);
    int32_t ret = bdm->ops.write((uintptr_t)bdm, decodeChunkId, offset, buf, len);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Write failed, bdm id(%u) len(%lu) ret(%d).", bdmId, len, ret);
        return ret;
    }
    return BDM_CODE_OK;
}

int32_t BdmReadAsync(uint64_t chunkId, uint64_t offset, void *buf, uint64_t len, BdmIoCtx *ioCtx)
{
    if (UNLIKELY(len == 0 || len > BDM_MAX_CHUNK_LENGTH || offset > BDM_MAX_CHUNK_LENGTH ||
                 len + offset > BDM_MAX_CHUNK_LENGTH)) {
        BDM_LOGERROR(0, "async read invalid  length(%llu), offset(%llu).", len, offset);
        return BDM_CODE_INVALID_PARAM;
    }

    if (UNLIKELY(buf == NULL || ioCtx == NULL)) {
        return BDM_CODE_ERR;
    }

    uint32_t bdmId = CHUNK_ID_TO_BDMID(chunkId);
    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.readAsync == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register read async function.");
        return BDM_CODE_ERR;
    }

    BdmAsyncOpsReq req = {0};
    req.objPtr = (uintptr_t)bdm;
    req.chunkId = DENCODE_CHUNK_ID(chunkId);
    req.offset = offset;
    req.buf = buf;
    req.len = len;
    req.ioCtx = ioCtx;
    int32_t ret = bdm->ops.readAsync(&req);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Read async failed, bdm id(%u) len(%lu) ret(%d).", bdmId, len, ret);
        return ret;
    }
    return BDM_CODE_OK;
}

int32_t BdmWriteAsync(uint64_t chunkId, uint64_t offset, void *buf, uint64_t len, BdmIoCtx *ioCtx)
{
    if (UNLIKELY(len == 0 || len > BDM_MAX_CHUNK_LENGTH || offset > BDM_MAX_CHUNK_LENGTH ||
                 len + offset > BDM_MAX_CHUNK_LENGTH)) {
        BDM_LOGERROR(0, "async write invalid  length(%llu), offset(%llu).", len, offset);
        return BDM_CODE_INVALID_PARAM;
    }

    if (UNLIKELY(buf == NULL || ioCtx == NULL)) {
        return BDM_CODE_ERR;
    }

    uint32_t bdmId = CHUNK_ID_TO_BDMID(chunkId);
    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.writeAsync == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register write async function.");
        return BDM_CODE_ERR;
    }

    BdmAsyncOpsReq req = {0};
    req.objPtr = (uintptr_t)bdm;
    req.chunkId = DENCODE_CHUNK_ID(chunkId);
    req.offset = offset;
    req.buf = buf;
    req.len = len;
    req.ioCtx = ioCtx;
    int32_t ret = bdm->ops.writeAsync(&req);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Write async failed, bdm id(%u) len(%lu) ret(%d).", bdmId, len, ret);
        return ret;
    }
    return BDM_CODE_OK;
}

static void BdmCompleteBatchIo(BdmBatchIo *io, int32_t ret)
{
    if (io != NULL && io->ioCtx != NULL && io->ioCtx->cb != NULL) {
        io->ioCtx->cb(io->ioCtx->ctx, ret);
    }
}

static bool BdmValidateBatchIo(BdmBatchIo *io, bool isRead)
{
    if (UNLIKELY(io == NULL || io->buf == NULL || io->ioCtx == NULL)) {
        BdmCompleteBatchIo(io, BDM_CODE_ERR);
        return false;
    }

    if (UNLIKELY(io->len == 0 || io->len > BDM_MAX_CHUNK_LENGTH || io->offset > BDM_MAX_CHUNK_LENGTH ||
                 io->len + io->offset > BDM_MAX_CHUNK_LENGTH)) {
        BDM_LOGERROR(0, "batch async %s invalid length(%llu), offset(%llu).", isRead ? "read" : "write", io->len,
                     io->offset);
        BdmCompleteBatchIo(io, BDM_CODE_INVALID_PARAM);
        return false;
    }
    return true;
}

static int32_t BdmSubmitBatchAsync(BdmBatchIo *ios, uint32_t ioNum, bool isRead)
{
    if (UNLIKELY(ios == NULL || ioNum == 0)) {
        return BDM_CODE_INVALID_PARAM;
    }

    BdmAsyncOpsReq *reqs = (BdmAsyncOpsReq *)calloc(ioNum, sizeof(BdmAsyncOpsReq));
    BdmBatchIo **validIos = (BdmBatchIo **)calloc(ioNum, sizeof(BdmBatchIo *));
    if (UNLIKELY(reqs == NULL || validIos == NULL)) {
        for (uint32_t i = 0; i < ioNum; i++) {
            BdmCompleteBatchIo(&ios[i], BDM_CODE_ERR);
        }
        free(reqs);
        free(validIos);
        return BDM_CODE_OK;
    }

    BdmObj *batchBdm = NULL;
    bool canUseBatch = true;
    uint32_t reqNum = 0;
    for (uint32_t i = 0; i < ioNum; i++) {
        if (!BdmValidateBatchIo(&ios[i], isRead)) {
            continue;
        }

        uint32_t bdmId = CHUNK_ID_TO_BDMID(ios[i].chunkId);
        BdmObj *bdm = BdmGetBdmObj(bdmId);
        if (UNLIKELY(bdm == NULL)) {
            BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
            BdmCompleteBatchIo(&ios[i], BDM_CODE_NOT_EXIST);
            continue;
        }

        if (batchBdm == NULL) {
            batchBdm = bdm;
        } else if (batchBdm != bdm) {
            canUseBatch = false;
        }

        reqs[reqNum].objPtr = (uintptr_t)bdm;
        reqs[reqNum].chunkId = DENCODE_CHUNK_ID(ios[i].chunkId);
        reqs[reqNum].offset = ios[i].offset;
        reqs[reqNum].buf = ios[i].buf;
        reqs[reqNum].len = ios[i].len;
        reqs[reqNum].ioCtx = ios[i].ioCtx;
        validIos[reqNum] = &ios[i];
        reqNum++;
    }

    if (reqNum == 0) {
        free(reqs);
        free(validIos);
        return BDM_CODE_OK;
    }

    if (canUseBatch && batchBdm != NULL) {
        int32_t (*batchFunc)(BdmAsyncOpsReq *, uint32_t) = isRead ? batchBdm->ops.readBatchAsync :
                                                                    batchBdm->ops.writeBatchAsync;
        if (batchFunc != NULL) {
            int32_t ret = batchFunc(reqs, reqNum);
            free(reqs);
            free(validIos);
            return ret;
        }
    }

    for (uint32_t i = 0; i < reqNum; i++) {
        BdmObj *bdm = (BdmObj *)reqs[i].objPtr;
        int32_t ret = isRead ? bdm->ops.readAsync(&reqs[i]) : bdm->ops.writeAsync(&reqs[i]);
        if (UNLIKELY(ret != BDM_CODE_OK)) {
            BdmCompleteBatchIo(validIos[i], ret);
        }
    }
    free(reqs);
    free(validIos);
    return BDM_CODE_OK;
}

int32_t BdmReadBatchAsync(BdmBatchIo *ios, uint32_t ioNum)
{
    return BdmSubmitBatchAsync(ios, ioNum, true);
}

int32_t BdmWriteBatchAsync(BdmBatchIo *ios, uint32_t ioNum)
{
    return BdmSubmitBatchAsync(ios, ioNum, false);
}

int32_t BdmGetCapacity(uint32_t bdmId, uint64_t *totalCapacity, uint64_t *usedCapacity)
{
    if (UNLIKELY(totalCapacity == NULL || usedCapacity == NULL)) {
        return BDM_CODE_ERR;
    }

    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.getcap == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register get capacity function.");
        return BDM_CODE_ERR;
    }

    int32_t ret = bdm->ops.getcap((uintptr_t)bdm, totalCapacity, usedCapacity);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Get cap failed, bdm id(%u) ret(%d).", bdmId, ret);
        return ret;
    }
    return BDM_CODE_OK;
}

int32_t BdmResetScanPool(uint32_t bdmId)
{
    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.allocatorReset == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, allocator reset function is not registered.");
        return BDM_CODE_ERR;
    }

    int32_t ret = bdm->ops.allocatorReset((uintptr_t)bdm);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Reset allocator failed, bdm id(%u) ret(%d).", bdmId, ret);
        return ret;
    }
    return BDM_CODE_OK;
}

BdmDiskState BdmGetDiskStatus(uint32_t bdmId)
{
    return BdmGetBdmStatus(bdmId);
}

int32_t BdmGetNextUsedChunkId(uint32_t bdmId, uint64_t *chunkId, uint64_t *chunkSize, uint64_t *bucketId,
                              uint64_t *bucketOffset)
{
    if (UNLIKELY(chunkId == NULL || chunkSize == NULL || bucketId == NULL || bucketOffset == NULL)) {
        return BDM_CODE_ERR;
    }

    BdmObj *bdm = BdmGetBdmObj(bdmId);
    if (UNLIKELY(bdm == NULL)) {
        BDM_LOGERROR(0, "Invalid bdm id(%u), not exist bdm object.", bdmId);
        return BDM_CODE_NOT_EXIST;
    }

    if (UNLIKELY(bdm->ops.nextchunk == NULL)) {
        BDM_LOGERROR(0, "Invalid ops, not register next chunk function.");
        return BDM_CODE_ERR;
    }

    int32_t ret = bdm->ops.nextchunk((uintptr_t)bdm, chunkId, chunkSize, bucketId, bucketOffset);
    if (ret == BDM_CODE_SCAN_OFF) {
        return ret;
    }
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Scan failed, bdm id(%u) ret(%d).", bdmId, ret);
        return ret;
    }
    *chunkId = ENCODE_CHUNK_ID(*chunkId, bdmId);
    BDM_LOGDEBUG(0, "Recover one, chunk(%lu) bucketId(%lu) bucketOffset(%lu).", *chunkId, *bucketId, *bucketOffset);
    return BDM_CODE_OK;
}

int32_t BdmInit(void)
{
    if (UNLIKELY(g_bdmInit == 1UL)) {
        BDM_LOGINFO(0, "Bdm already init succeed.");
        return RETURN_OK;
    }

    int32_t ret = BdmObjInit();
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Bdm obj init failed, ret(%d).", ret);
        return ret;
    }

    ret = BdmDiskInit();
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Bdm disk obj init failed, ret(%d).", ret);
        (void)BdmDiskExit();
        return ret;
    }

    g_bdmInit = 1UL;
    BDM_LOGINFO(0, "Bdm init succeed.");
    return BDM_CODE_OK;
}

int32_t BdmExit(void)
{
    if (UNLIKELY(g_bdmInit == 0UL)) {
        return BDM_CODE_OK;
    }

    int32_t result = BDM_CODE_OK;
    int32_t ret = BdmDiskExit();
    if (ret != BDM_CODE_OK) {
        result = ret;
    }

    uint32_t diskCount = g_bdmDiskMaxId;
    for (uint32_t diskId = 0; diskId < diskCount; diskId++) {
        ret = BdmDestroy(diskId);
        if (ret != BDM_CODE_OK && ret != BDM_CODE_NOT_EXIST) {
            BDM_LOGERROR(0, "Bdm destroy failed, diskId(%u), ret(%d).", diskId, ret);
            result = ret;
        }
    }

    g_bdmDiskCount = 0UL;
    g_bdmDiskMaxId = 0UL;
    g_bdmStart = 0UL;
    g_bdmInit = 0UL;
    g_bdmDiskHeadPad = 0UL;
    g_bdmVirtualSlotIndex = 0UL;
    g_bdmVirtualSlotCount = 0UL;
    BDM_LOGINFO(0, "Bdm exit finished, result(%d).", result);
    return result;
}

int32_t BdmCalculateVirtualRegion(uint64_t capacity, uint64_t chunkSize, uint32_t slotIndex, uint32_t slotCount,
                                  uint64_t *regionOffset, uint64_t *regionLength)
{
    if (UNLIKELY(regionOffset == NULL || regionLength == NULL || slotCount == 0 ||
                 slotCount > BDM_VIRTUAL_LAYOUT_SLOT_NUM || slotIndex >= slotCount ||
                 chunkSize < BDM_MIN_CHUNK_LENGTH || chunkSize > BDM_MAX_CHUNK_LENGTH)) {
        return BDM_CODE_INVALID_PARAM;
    }

    /* Derive regions from one 16-way grid; non-divisor device counts leave tail slots unused. */
    uint64_t smallestRegionLength = (capacity / BDM_VIRTUAL_LAYOUT_SLOT_NUM) / BDM_ALIGN_SIZE * BDM_ALIGN_SIZE;
    if (UNLIKELY(smallestRegionLength < BDM_RESTORE_META_SIZE + chunkSize)) {
        BDM_LOGERROR(0, "Virtual disk region is too small, capacity(%llu), chunkSize(%llu), slotCount(%u).", capacity,
                     chunkSize, slotCount);
        return BDM_CODE_INVALID_PARAM;
    }

    uint64_t length = smallestRegionLength * (BDM_VIRTUAL_LAYOUT_SLOT_NUM / slotCount);
    *regionOffset = length * slotIndex;
    *regionLength = length;
    return BDM_CODE_OK;
}

static int32_t BdmDevicesCreate(uint32_t diskId, char *name, uint64_t offset, uint64_t length, uint64_t chunkSize)
{
    if (UNLIKELY(name == NULL)) {
        BDM_LOGERROR(0, "Disk path is null.");
        return BDM_CODE_ERR;
    }

    BdmCreatePara para = {0};
    int32_t ret = strncpy_s(para.name, BDM_NAME_LEN, name, strlen(name));
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Sprintf device name failed, ret(%d).", ret);
        return BDM_CODE_ERR;
    }

    ret = sprintf_s(para.sn, BDM_SN_LEN, "%s_%u", "bio_file", diskId);
    if (UNLIKELY(ret < 0)) {
        BDM_LOGERROR(0, "Sprintf device sn failed, ret(%d).", ret);
        return BDM_CODE_ERR;
    }

    para.offset = offset;
    para.length = length;
    para.bdmId = diskId;
    para.pad = g_bdmDiskHeadPad;
    para.minChunkSize = chunkSize;
    para.maxChunkSize = chunkSize;
    uint32_t bdmId;
    ret = BdmCreate(&para, &bdmId);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        return ret;
    }

    BDM_LOGINFO(0, "Create disk success, DiskId(%u) BdmId(%u) chunkSize(%lu) offset(%lu) length(%lu).", diskId, bdmId,
                chunkSize, offset, length);
    return ret;
}

static bool IsDiskFile(char *path)
{
    struct stat pathStat;
    if (stat(path, &pathStat) != 0) {
        // 获取状态失败，可能是路径不存在或无权限
        return false;
    }
    if (S_ISBLK(pathStat.st_mode)) {
        // 是块设备
        return true;
    }
    return false;
}

static int32_t BdmStartCheck(DiskDevices *diskList, uint64_t chunkSize)
{
    if (UNLIKELY(diskList == NULL)) {
        return BDM_CODE_ERR;
    }
    if (UNLIKELY(diskList->num > DISK_DEV_NUM)) {
        BDM_LOGERROR(0, "Disk device num input failed, diskNum(%u), limit(%u).", diskList->num, (uint32_t)DISK_DEV_NUM);
        return BDM_CODE_INVALID_PARAM;
    }
    if (chunkSize < BDM_MIN_CHUNK_LENGTH || chunkSize > BDM_MAX_CHUNK_LENGTH) { // chunkSize必须满足[1M, 16M].
        BDM_LOGERROR(0, "Disk device param input failed.");
        return BDM_CODE_INVALID_PARAM;
    }
    return BDM_CODE_OK;
}

static int32_t BdmStartInternal(DiskDevices *diskList, uint64_t chunkSize, uint32_t slotIndex, uint32_t slotCount)
{
    if (UNLIKELY(g_bdmStart == 1UL)) {
        BDM_LOGINFO(0, "Bdm already start succeed.");
        return RETURN_OK;
    }
    int32_t ret = BdmStartCheck(diskList, chunkSize);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        return ret;
    }

    uint32_t diskId;
    uint32_t failCnt = 0;
#ifndef DEBUG_UT
    for (diskId = 0; diskId < diskList->num; diskId++) {
        if (IsDiskFile(diskList->list[diskId].path) == false) {
            BDM_LOGERROR(0, "Check devices letter failed, diskId(%u).", diskId);
            return BDM_CODE_ERR;
        }
    }
#endif
    for (diskId = 0; diskId < diskList->num; diskId++) {
        uint64_t regionOffset = 0;
        uint64_t regionLength = diskList->diskCaps[diskId];
        if (slotCount != 0) {
            ret = BdmCalculateVirtualRegion(diskList->diskCaps[diskId], chunkSize, slotIndex, slotCount, &regionOffset,
                                            &regionLength);
            if (UNLIKELY(ret != BDM_CODE_OK)) {
                BDM_LOGERROR(0, "Calculate virtual disk region failed, diskId(%u), ret(%d).", diskId, ret);
                failCnt++;
                continue;
            }
        }
        ret = BdmDevicesCreate(diskId, diskList->list[diskId].path, regionOffset, regionLength, chunkSize);
        if (UNLIKELY(ret != BDM_CODE_OK)) {
            BDM_LOGERROR(0, "Create devices failed, diskId(%u) ret(%d).", diskId, ret);
            failCnt++;
        }
    }

    // 检查磁盘设备创建结果.
    if ((diskList->num != 0) && (failCnt == diskList->num)) {
        BDM_LOGERROR(0, "Create devices all disks failed, disk num(%u), ret(%d).", diskList->num, ret);
        return ret;
    }
    g_bdmStart = 1UL;
    g_bdmDiskCount = diskList->num - failCnt;
    g_bdmDiskMaxId = diskList->num;
    BDM_LOGINFO(0, "Bdm start succeed, create device num is %u.", g_bdmDiskCount);
    return BDM_CODE_OK;
}

int32_t BdmStart(DiskDevices *diskList, uint64_t chunkSize)
{
    return BdmStartInternal(diskList, chunkSize, 0, 0);
}

int32_t BdmStartVirtual(DiskDevices *diskList, uint64_t chunkSize, uint32_t slotIndex, uint32_t slotCount)
{
    if (UNLIKELY(g_bdmStart == 1UL)) {
        BDM_LOGINFO(0, "Bdm already start succeed.");
        return BDM_CODE_OK;
    }
    int32_t ret = BdmStartCheck(diskList, chunkSize);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        return ret;
    }
    if (UNLIKELY(diskList->num == 0 || slotCount == 0 || slotCount > BDM_VIRTUAL_LAYOUT_SLOT_NUM ||
                 slotIndex >= slotCount)) {
        BDM_LOGERROR(0, "Virtual slot param input failed, diskNum(%u), slotIndex(%u), slotCount(%u).", diskList->num,
                     slotIndex, slotCount);
        return BDM_CODE_INVALID_PARAM;
    }
    for (uint32_t diskId = 0; diskId < diskList->num; diskId++) {
        uint64_t regionOffset = 0;
        uint64_t regionLength = 0;
        ret = BdmCalculateVirtualRegion(diskList->diskCaps[diskId], chunkSize, slotIndex, slotCount, &regionOffset,
                                        &regionLength);
        if (UNLIKELY(ret != BDM_CODE_OK)) {
            return ret;
        }
    }
    if (BDM_VIRTUAL_LAYOUT_SLOT_NUM % slotCount != 0) {
        BDM_LOGWARN(0,
                    "Virtual slot count(%u) does not evenly divide layout slot limit(%u); "
                    "unassigned tail slots will remain unused.",
                    slotCount, (uint32_t)BDM_VIRTUAL_LAYOUT_SLOT_NUM);
    }

    g_bdmVirtualSlotIndex = slotIndex;
    g_bdmVirtualSlotCount = slotCount;
    g_bdmDiskHeadPad = BdmBuildVirtualDiskHeadPad(slotIndex, slotCount);
    BDM_LOGINFO(0, "Start bdm virtual layout, version(%u), slotIndex(%u), slotCount(%u).",
                BDM_DISK_HEAD_VIRTUAL_LAYOUT_VERSION, slotIndex, slotCount);
    ret = BdmStartInternal(diskList, chunkSize, slotIndex, slotCount);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        g_bdmVirtualSlotIndex = 0;
        g_bdmVirtualSlotCount = 0;
        g_bdmDiskHeadPad = 0;
    }
    return ret;
}

int32_t BdmAttachDisk(char *diskPath, uint64_t chunkSize, uint64_t diskCap, uint32_t *newDiskId,
                      uint64_t *virtualCapacity)
{
    // Attaching the same path again returns the existing disk instead of
    // consuming a new monotonic id, so a retry after a partial add-disk
    // failure cannot wedge the contiguous-id assumption.
    for (uint32_t existingId = 0; existingId < g_bdmDiskMaxId; ++existingId) {
        char existingPath[BDM_NAME_LEN] = {0};
        if (BdmGetDiskPath(existingId, existingPath, sizeof(existingPath)) != BDM_CODE_OK) {
            continue;
        }
        if (strcmp(existingPath, diskPath) != 0) {
            continue;
        }
        uint64_t totalCapacity = 0;
        uint64_t usedCapacity = 0;
        int32_t capRet = BdmGetCapacity(existingId, &totalCapacity, &usedCapacity);
        if (UNLIKELY(capRet != BDM_CODE_OK)) {
            BDM_LOGERROR(0, "Get existing disk capacity failed, diskId(%u), ret(%d).", existingId, capRet);
            return capRet;
        }
        if (newDiskId != NULL) {
            *newDiskId = existingId;
        }
        if (virtualCapacity != NULL) {
            *virtualCapacity = totalCapacity;
        }
        BDM_LOGINFO(0, "Bdm disk already attached, diskId(%u), device(%s), capacity(%llu).", existingId, diskPath,
                    (unsigned long long)totalCapacity);
        return BDM_CODE_OK;
    }

    if (UNLIKELY(g_bdmDiskMaxId >= DISK_DEV_NUM)) {
        BDM_LOGERROR(0, "Bdm attach failed, disk num reaches limit(%u).", (uint32_t)DISK_DEV_NUM);
        return BDM_CODE_INVALID_PARAM;
    }
    uint32_t diskId = g_bdmDiskMaxId;
    uint64_t regionOffset = 0;
    uint64_t regionLength = diskCap;
    int32_t ret = BDM_CODE_OK;
    if (g_bdmVirtualSlotCount != 0) {
        ret = BdmCalculateVirtualRegion(diskCap, chunkSize, g_bdmVirtualSlotIndex, g_bdmVirtualSlotCount, &regionOffset,
                                        &regionLength);
        if (UNLIKELY(ret != BDM_CODE_OK)) {
            return ret;
        }
    }
    ret = BdmDevicesCreate(diskId, diskPath, regionOffset, regionLength, chunkSize);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Create devices failed, diskId(%u) ret(%d).", diskId, ret);
        return ret;
    }
    __sync_fetch_and_add(&g_bdmDiskCount, 1);
    __sync_fetch_and_add(&g_bdmDiskMaxId, 1);
    if (newDiskId != NULL) {
        *newDiskId = diskId;
    }
    if (virtualCapacity != NULL) {
        *virtualCapacity = regionLength;
    }
    return BDM_CODE_OK;
}

int32_t BdmAttachDiskAt(char *diskPath, uint64_t chunkSize, uint64_t diskCap, uint32_t diskId, uint64_t *diskCapacity)
{
    if (UNLIKELY(diskPath == NULL || diskId >= g_bdmDiskMaxId)) {
        BDM_LOGERROR(0, "Bdm attach at reserved id failed, diskId(%u), maxDiskId(%u).", diskId, g_bdmDiskMaxId);
        return BDM_CODE_INVALID_PARAM;
    }

    uint64_t regionOffset = 0;
    uint64_t regionLength = diskCap;
    int32_t ret = BDM_CODE_OK;
    if (g_bdmVirtualSlotCount != 0) {
        ret = BdmCalculateVirtualRegion(diskCap, chunkSize, g_bdmVirtualSlotIndex, g_bdmVirtualSlotCount, &regionOffset,
                                        &regionLength);
        if (UNLIKELY(ret != BDM_CODE_OK)) {
            return ret;
        }
    }

    ret = BdmDevicesCreate(diskId, diskPath, regionOffset, regionLength, chunkSize);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BDM_LOGERROR(0, "Create reserved device failed, diskId(%u), ret(%d).", diskId, ret);
        return ret;
    }
    __sync_fetch_and_add(&g_bdmDiskCount, 1);

    // Startup did not recover this disk, so its persisted allocator and chunks
    // are not present in the in-memory Flow/WCache index. Recreate it as an
    // empty disk before any PT is allowed to route traffic to the slot.
    ret = BdmResetDisk((uint16_t)diskId);
    if (UNLIKELY(ret != BDM_CODE_OK)) {
        BdmSetDiskUsedStatus(diskId, false);
        BDM_LOGERROR(0, "Reset reserved device failed, diskId(%u), ret(%d).", diskId, ret);
        return ret;
    }

    if (diskCapacity != NULL) {
        uint64_t usedCapacity = 0;
        ret = BdmGetCapacity(diskId, diskCapacity, &usedCapacity);
        if (UNLIKELY(ret != BDM_CODE_OK)) {
            BdmSetDiskUsedStatus(diskId, false);
            BDM_LOGERROR(0, "Get reserved device capacity failed, diskId(%u), ret(%d).", diskId, ret);
            return ret;
        }
    }
    BDM_LOGINFO(0, "Attach reserved disk success, diskId(%u), device(%s).", diskId, diskPath);
    return BDM_CODE_OK;
}

int32_t BdmUpdate(char *diskPath, uint64_t chunkSize, uint64_t diskCap)
{
    return BdmAttachDisk(diskPath, chunkSize, diskCap, NULL, NULL);
}

uint32_t BdmGetDiskCount()
{
    return g_bdmDiskCount;
}
