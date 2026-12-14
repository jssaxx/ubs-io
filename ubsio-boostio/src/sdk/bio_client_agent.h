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

#ifndef BIO_CLIENT_AGENT_H
#define BIO_CLIENT_AGENT_H

#include <mutex>
#include "bio.h"
#include "bio_err.h"
#include "bio_ref.h"
#include "bio_tracepoint_helper.h"
#include "cache_slice.h"
#include "cm.h"
#include "message.h"
#include "net_engine.h"

namespace ock {
namespace bio {
namespace agent {
class BioClientAgent;
using BioClientAgentPtr = Ref<BioClientAgent>;
// Direct-call facade used by the SDK.
//
// In SEPARATES mode this class still sends local-server requests through
// BioClientNet. In CONVERGENCE and STANDALONE mode it loads libbio_server.so,
// binds exported C functions, and calls them in-process. This keeps MirrorClient
// independent from dlopen details and from the IPC/RPC transport choice.
class BioClientAgent {
public:
    struct FlowInfo {
        uint64_t flowId;
        bool isDegrade;
        uint64_t index;
        uint64_t offset;
        bool isNewFlow;
    };

public:
    using BioServerStartFuncPtr = int32_t (*)();
    using BioServerExitFuncPtr = void (*)();
    using GetRuntimeConfigFuncPtr = int32_t (*)(StandaloneRuntimeConfigResponse *);
    using GetUnderFsTypeFuncPtr = int32_t (*)(BioUnderFsType *);
    using GetConfigInfoFuncPtr = int32_t (*)(BioConfigInfo *);
    using GetBioServerCrcFlagFuncPtr = bool (*)();
    using GetBioServerCliFlagFuncPtr = bool (*)();
    using GetBioServerPromethuesToggleFuncPtr = bool (*)();
    using GetBioServerListenAddressFuncPtr = const char *(*)();
    using GetBioServertimeOutFuncPtr = uint32_t (*)();
    using GetBioServerScrapeIntervalSecFuncPtr = uint32_t (*)();
    using GetBioServerNetEngineFuncPtr = uintptr_t (*)();
    using GetLocalNidFuncPtr = int32_t (*)(GetLocalNidResponse *);
    using GetQuotaInfoFuncPtr = int32_t (*)(QueryQuotaRequest *, QueryQuotaResponse *);
    using AllocQuotaFuncPtr = int32_t (*)(AllocQuotaRequest *, AllocQuotaResponse *);
    using FreeQuotaFuncPtr = int32_t (*)(FreeQuotaRequest *);
    using GetNodeViewFuncPtr = int32_t (*)(QueryNodeViewRequest *, QueryNodeViewResponse *);
    using GetPtViewFuncPtr = int32_t (*)(QueryPtViewRequest *, QueryPtViewResponse *);
    using CreateFlowMasterFuncPtr = int32_t (*)(CreateFlowRequest *, CreateFlowResponse *);
    using CreateFlowSlaveFuncPtr = int32_t (*)(CreateFlowRequest *);
    using DestroyFlowFuncPtr = int32_t (*)(DestroyFlowRequest *);
    using NotifyUpdateFuncPtr = int32_t (*)(NotifyUpdateRequest *);
    using CheckUpdateReadyFuncPtr = int32_t (*)(CheckUpdateReadyRequest *, CheckUpdateReadyResponse *);
    using GetSliceFuncPtr = int32_t (*)(GetSliceRequest *, GetSliceResponse **);
    using PutFuncPtr = int32_t (*)(PutRequest *, PutResponse *);
    using GetFuncPtr = int32_t (*)(GetRequest *, GetResponse *);
    using BatchGetFuncPtr = int32_t (*)(BatchGetRequest *, BatchGetResponse *);
    using BatchExistFuncPtr = int32_t (*)(BatchExistRequest *, BatchExistResponse *);
    using BatchExistStandaloneFuncPtr = int32_t (*)(const char **, ObjLocation *, uint32_t, bool *);
    using DeleteFuncPtr = int32_t (*)(DeleteRequest *);
    using AddDiskFuncPtr = int32_t (*)(AddDiskRequest *, AddDiskResponse *);
    using StatFuncPtr = int32_t (*)(StatRequest *, StatResponse *);
    using BatchStatFuncPtr = int32_t (*)(const char **, ObjLocation *, uint32_t, BatchObjStat *, char *const *);
    using ListFuncPtr = int32_t (*)(ListRequest *, ListResponse **);
    using LoadFuncPtr = int32_t (*)(LoadRequest *);
    using GetCacheHitLocalFuncPtr = int32_t (*)(CacheHitResponse *);
    using CalcCacheResourceLocalFuncPtr = int32_t (*)(CacheResourceRequest *, CacheResourceResponse *);
    using GetTracePointsLocalFuncPtr = int32_t (*)(GetTracePointsResponse *);
    using RegisterMetaEventCallbackFuncPtr = int32_t (*)(UbsioMetaEventCallbackC, void *);
    using ScanKeyFuncPtr = int32_t (*)(const UbsioKvKeyInfo **, uint64_t *, bool *);

    BioClientAgent() : mLocalNid(CmNodeId(0, UINT16_MAX)), localPid(static_cast<uint32_t>(getpid())) {}

    ~BioClientAgent() = default;

    static BioClientAgentPtr &Instance()
    {
        static auto instance = MakeRef<BioClientAgent>();
        return instance;
    }

    BResult Initialize(WorkerMode mode);

    void Exit();

    BResult RegisterMetaEventCallback(UbsioMetaEventCallbackC callback, void *context);

    BResult ScanKey(const UbsioKvKeyInfo **items, uint64_t *count, bool *hasMore);

    NetEnginePtr GetNetService()
    {
        uintptr_t netPtr = getNetEngineOp();
        NetEnginePtr netEngine = MakeRef<NetEngine>();
        netEngine = reinterpret_cast<NetEngine *>(netPtr);
        return netEngine;
    }

    bool GetConfigCrcFlag();

    bool GetConfigCliFlag();

    bool GetConfigPrometheusToggle();

    const char *GetPrometheusListenAddress();

    uint32_t GetNegoWorkIoTimeOut();

    uint32_t GetPrometheusScrapeIntervalSec();

    BResult GetLocalNodeInfo(uint16_t &protocol, CmNodeId &localNid);

    // Read server runtime config without an IPC ShmInit request.
    // Used by STANDALONE so BioClientNet can expose config getters while no
    // NetEngine, shm fd, or RPC channel exists.
    BResult GetRuntimeConfig(StandaloneRuntimeConfigResponse &rsp);

    BResult GetUnderFsType(BioUnderFsType *type);

    BResult GetConfigInfo(BioConfigInfo &info);

    BResult GetLocalQuotaInfo(bool &enable, uint64_t &preloadSize);

    BResult AllocQuota(AllocQuotaRequest &req, uint64_t &expectPreloadSize);

    BResult FreeQuota(FreeQuotaRequest &req);

    BResult GetClusterNodeView(uint64_t &curNodeTimes, std::map<CmNodeId, CmNodeInfo, CmNodeIdCmp> &nodeView);

    BResult GetPtView(uint64_t &curPtTimes, std::map<uint16_t, CmPtInfo> &ptView);

    BResult CreateFlowLocal(pid_t procId, CmPtInfo &ptEntry, uint16_t ptId, uint16_t opType, FlowInfo &flowInfo);

    BResult DestroyFlowLocal(pid_t procId, CmPtInfo &ptEntry, uint16_t ptId, uint64_t flowId);

    BResult CreateDataMessageMemPool(pid_t procId, uint64_t &memPoolSize, int32_t &memFd, uint64_t &offset,
                                     uint64_t &blockSize);

    BResult PrepareResource(CmPtInfo &ptEntry, uint64_t flowId, uint64_t offset, uint64_t index, uint64_t length,
                            GetSliceResponse **rsp);

    // Put to the local server. Direct modes call the exported Put function and
    // invoke callback synchronously. SEPARATES mode sends an IPC request.
    void PutLocal(PutRequest *req, Callback &callback);

    // Get from the local server. Direct modes pass the user buffer address to
    // the exported Get function; server writes data to that address directly.
    BResult GetLocal(GetRequest &req, char *value, uint64_t &realLen);

    BResult BatchGetKeyDiskAddrLocal(BatchParseKeyAddrRequest *req, uint32_t reqLen, KeyAddrInfo *infos);

    void BatchGetLocal(BatchGetRequest *req, uint32_t reqLen, Callback callback);

    BResult BatchGetLocalSync(BatchGetRequest *req, BatchGetResponse &rsp);

    BResult GetLocal(GetRequest &req, char *value, Callback callback);

    void DeleteLocal(DeleteRequest &req, Callback &callback);

    BResult AddDisk(AddDiskRequest &req, AddDiskResponse &rsp);

    BResult ListLocal(ListRequest &req, std::unordered_map<std::string, ObjStat> &objs);

    BResult StatLocal(StatRequest &req, ObjStat &objInfo);

    BResult BatchStatLocalSync(const char **keys, ObjLocation *locations, uint32_t count, BatchObjStat *stats,
                               char *const *sessions = nullptr);

    BResult BatchExistStandaloneLocalSync(const char **keys, ObjLocation *locations, uint32_t count, bool *results);

    void BatchExistLocal(uint32_t reqLen, BatchExistRequest *req, Callback &callback);

    BResult NotifyUpdate(bool &flag);

    BResult SendNotifyUpdateRequestLocal(NotifyUpdateRequest &req);

    BResult CheckUpdateReady();

    BResult SendCheckUpdateReadyRequestLocal(CheckUpdateReadyRequest &req, CheckUpdateReadyResponse &rsp);

    BResult LoadLocal(LoadRequest &req);

    BResult GetCacheHitLocal(CacheHitRequest &req, std::unordered_map<uint16_t, CacheHitDesc> &nodeDesc);

    BResult CalcCacheResourceLocal(CacheResourceRequest &req, std::vector<CacheResourcesDesc> &nodeDesc);

    BResult GetTracePointsLocal(GetTracePointsRequest &req, GetTracePointsResponse &rsp);

    BResult GetTracePointsLocal(GetTracePointsRequest &req, std::map<uint16_t, TraceDatabase> &nodesTracePoints);

    BResult SendGetNodeInfoRequest(uint16_t masterPtId, uint16_t slavePtId, FileLocationQueryRsp &rsp);

    BResult SendPrepareResourceLocal(CmPtInfo &ptEntry, uint64_t flowId, uint64_t offset, uint64_t index,
                                     uint64_t length, GetSliceResponse **rsp);

    bool CheckGetSliceRsp(GetSliceResponse **rsp);

private:
    BResult InitUpgradeOperation();

    BResult InitOperation();

    void *LoadFunction(const char *name);

    void UnloadServerLibrary();

    void ResetLoadedOperations();

    // Direct mode means client and server share one process address space.
    // CONVERGENCE still has NetEngine, STANDALONE does not.
    bool IsDirectMode() const;

    BResult SendGetLocalNodeInfoRequest(uint16_t &protocol, CmNodeId &localNid);

    BResult SendCreateFlowRequestLocal(CmPtInfo &ptEntry, uint16_t ptId, uint16_t opType, FlowInfo &flowInfo);

    BResult SendDestroyFlowRequestLocal(CmPtInfo &ptEntry, uint16_t ptId, uint64_t flowId);

    void SendPutRequestLocal(PutRequest *req, Callback &callback);

    BResult SendGetRequestLocal(GetRequest &req, char *value, uint64_t &realLen);

    BResult SendBatchGetKeyDiskAddrRequestLocal(BatchParseKeyAddrRequest *req, uint32_t reqLen, KeyAddrInfo *infos);

    BResult SendBatchGetRequestLocal(BatchGetRequest *req, int32_t *results, uint64_t *realLengths, uint32_t reqLen);

    BResult SendGetRequestLocal(GetRequest &req, Callback callback);

    void SendDeleteRequestLocal(DeleteRequest &req, Callback &callback);

    BResult SendAddDiskRequest(AddDiskRequest &req, AddDiskResponse &rsp);

    BResult CallServerListIntf(ListRequest &req, std::unordered_map<std::string, ObjStat> &objs);

    BResult SendListRequestLocal(ListRequest &req, std::unordered_map<std::string, ObjStat> &objs);

    BResult SendStatRequestLocal(StatRequest &req, ObjStat &objInfo);

    BResult SendLoadRequestLocal(LoadRequest &req);

    BResult SendCacheHitRequestLocal(CacheHitRequest &req, CacheHitResponse &rsp);

    BResult SendCacheResourceRequestLocal(CacheResourceRequest &req, CacheResourceResponse &rsp);

    BResult SendGetLocalTracePointsRequest(GetTracePointsRequest &req, GetTracePointsResponse &rsp);

    DEFINE_REF_COUNT_FUNCTIONS;

private:
    WorkerMode mMode = CONVERGENCE;
    CmNodeId mLocalNid;
    uint32_t localPid;
    DEFINE_REF_COUNT_VARIABLE;

    void *handler = nullptr;
    BioServerStartFuncPtr startOp = nullptr;
    BioServerStartFuncPtr standaloneStartOp = nullptr;
    BioServerExitFuncPtr exitOp = nullptr;
    GetRuntimeConfigFuncPtr getRuntimeConfigOp = nullptr;
    GetUnderFsTypeFuncPtr getUnderFsTypeOp = nullptr;
    GetConfigInfoFuncPtr getConfigInfoOp = nullptr;
    GetBioServerCrcFlagFuncPtr getCrcFlag = nullptr;
    GetBioServerCliFlagFuncPtr getCliFlag = nullptr;
    GetBioServerPromethuesToggleFuncPtr getPrometheusToggle = nullptr;
    GetBioServerListenAddressFuncPtr getListenAddress = nullptr;
    GetBioServertimeOutFuncPtr getTimeOut = nullptr;
    GetBioServerScrapeIntervalSecFuncPtr getScrapeIntervalSec = nullptr;
    GetBioServerNetEngineFuncPtr getNetEngineOp = nullptr;
    GetLocalNidFuncPtr getLocalNidOp = nullptr;
    GetQuotaInfoFuncPtr getQuotaInfoOp = nullptr;
    AllocQuotaFuncPtr allocQuotaOp = nullptr;
    FreeQuotaFuncPtr freeQuotaOp = nullptr;
    GetNodeViewFuncPtr getNodeViewOp = nullptr;
    GetPtViewFuncPtr getPtViewOp = nullptr;
    CreateFlowMasterFuncPtr createFlowMasterOp = nullptr;
    CreateFlowSlaveFuncPtr createFlowSlaveOp = nullptr;
    DestroyFlowFuncPtr destroyFlowOp = nullptr;
    NotifyUpdateFuncPtr notifyUpdateOp = nullptr;
    CheckUpdateReadyFuncPtr checkUpdateReadyOp = nullptr;
    GetSliceFuncPtr getSliceOp = nullptr;
    PutFuncPtr putOp = nullptr;
    GetFuncPtr getOp = nullptr;
    BatchGetFuncPtr batchGetOp = nullptr;
    BatchExistFuncPtr batchExistOp = nullptr;
    BatchExistStandaloneFuncPtr batchExistStandaloneOp = nullptr;
    DeleteFuncPtr deleteOp = nullptr;
    AddDiskFuncPtr addDiskOp = nullptr;
    StatFuncPtr statOp = nullptr;
    BatchStatFuncPtr batchStatOp = nullptr;
    ListFuncPtr listOp = nullptr;
    LoadFuncPtr loadOp = nullptr;
    GetCacheHitLocalFuncPtr cacheHitOp = nullptr;
    CalcCacheResourceLocalFuncPtr cacheResourceOp = nullptr;
    GetTracePointsLocalFuncPtr getTracePointsOp = nullptr;
    RegisterMetaEventCallbackFuncPtr registerMetaEventCallbackOp = nullptr;
    ScanKeyFuncPtr scanKeyOp = nullptr;
    std::mutex mMetaEventCallbackLock;
    UbsioMetaEventCallbackC mMetaEventCallback = nullptr;
    void *mMetaEventCallbackContext = nullptr;
    bool mMetaEventCallbackConfigured{false};
};
} // namespace agent
} // namespace bio
} // namespace ock
#endif
