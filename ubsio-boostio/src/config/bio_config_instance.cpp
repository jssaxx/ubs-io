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

#include "bio_config_instance.h"
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sstream>
#include "bio_file_util.h"
#include "bio_ip_util.h"
#include "bio_log.h"

namespace ock {
namespace bio {
namespace {
constexpr const char *BIO_CONFIG_ENV = "UBSIO_CONFIG_PATH";
constexpr uint32_t LOG_DIR_MODE = S_IRWXU | S_IRGRP | S_IXGRP;
constexpr uint64_t GB_SIZE = 1024 * 1024 * 1024;
constexpr uint64_t MB_SIZE = 1024 * 1024;
constexpr uint32_t DISK_PATH_CONFIG_MAX_NUM = DEVICE_SIZE * NO_4;

bool ResolveConfigPath(std::string &configPath)
{
#ifdef DEBUG_UT
    configPath = "./ubsio_old.conf";
    return true;
#else
    const char *envConfPath = getenv(BIO_CONFIG_ENV);
    if (envConfPath != nullptr && envConfPath[0] != '\0') {
        configPath = envConfPath;
        return FileUtil::IsAbsoluteRegularFile(configPath);
    }
    configPath = CONFIG_PATH;
    return true;
#endif
}

} // namespace

void BioConfig::LoadDefaultConf()
{
    /* load net config for fs */
    AddStrConf(NET_DATA_PROTOCOL, VStrEnum::Create(NET_DATA_PROTOCOL.first, "tcp||rdma"));
    AddStrConf(NET_RPC_DATA_BUSY_POLL_MODE, VStrBoolRange::Create(NET_RPC_DATA_BUSY_POLL_MODE.first));
    AddIntConf(NET_RPC_DATA_WORKERS_COUNT, VIntRange::Create(NET_RPC_DATA_WORKERS_COUNT.first, NO_1, NO_16));
    AddStrConf(NET_IPC_DATA_BUSY_POLL_MODE, VStrBoolRange::Create(NET_IPC_DATA_BUSY_POLL_MODE.first));
    AddIntConf(NET_IPC_DATA_WORKERS_COUNT, VIntRange::Create(NET_IPC_DATA_WORKERS_COUNT.first, NO_1, NO_128));
    /* don't allow empty */
    AddStrConf(NET_DATA_IP_MASK, VIpv4MaskValidator::Create(NET_DATA_IP_MASK.first, false));
    AddIntConf(NET_DATA_PORT, VIntRange::Create(NET_DATA_PORT.first, NO_7201, NO_7800));
    AddIntConf(NET_SEGMENT_SIZE);
    /* load net config for cm */
    /* don't allow empty */
    AddIntConf(NET_RECV_REQUEST_HANDLE_THREAD_NUM,
               VIntRange::Create(NET_RECV_REQUEST_HANDLE_THREAD_NUM.first, NO_8, NO_512));
    AddIntConf(NET_RECV_REQUEST_HANDLE_QUEUE_SIZE,
               VIntRange::Create(NET_RECV_REQUEST_HANDLE_QUEUE_SIZE.first, NO_1024, NO_65535));

    /* load log info */
    AddStrConf(LOG_LEVEL, VStrEnum::Create(LOG_LEVEL.first, "error||warn||info||debug||trace"));
    AddStrConf(LOG_PATH, VStrNotNull::Create(LOG_PATH.first));
    AddIntConf(SEGMENT_SIZE_MB, VIntRange::Create(SEGMENT_SIZE_MB.first, NO_1, NO_16));
    AddIntConf(MEM_CAPACITY_SIZE_GB, VIntRange::Create(MEM_CAPACITY_SIZE_GB.first, NO_U64_0, NO_3 * NO_1024));
    AddIntConf(SDK_MEM_CAPACITY_SIZE_MB, VIntRange::Create(SDK_MEM_CAPACITY_SIZE_MB.first, NO_U64_0, NO_4194304));
    AddStrConf(DISK_CONF_PATH);
    AddStrConf(BDM_IO_ENGINE, VStrEnum::Create(BDM_IO_ENGINE.first, "sync||io_uring"));
    AddStrConf(BDM_IO_URING_SQPOLL_MODE, VStrEnum::Create(BDM_IO_URING_SQPOLL_MODE.first, "auto||required||disabled"));
    AddIntConf(BDM_SYNC_WORKER_NUM, VIntRange::Create(BDM_SYNC_WORKER_NUM.first, NO_1, NO_64));
    AddIntConf(STANDALONE_DEVICE_COUNT, VIntRange::Create(STANDALONE_DEVICE_COUNT.first, 0, DEVICE_SIZE));
    AddStrConf(STANDALONE_FORCE_NEW_DISK, VStrBoolRange::Create(STANDALONE_FORCE_NEW_DISK.first));
    AddIntConf(SDK_MEM_CAPACITY_SIZE_MB);

    AddIntConf(BIO_WCACHE_NEGOTIATE_DELAY, VIntRange::Create(BIO_WCACHE_NEGOTIATE_DELAY.first, NO_50, NO_1000));
    AddStrConf(DATA_CRC_ENABLE, VStrBoolRange::Create(DATA_CRC_ENABLE.first));
    AddStrConf(NDS_ENABLED, VStrBoolRange::Create(NDS_ENABLED.first));
    AddStrConf(BIO_TRACE_ENABLE, VStrBoolRange::Create(BIO_TRACE_ENABLE.first));
    AddStrConf(BIO_CACHE_QOS_ENABLE, VStrBoolRange::Create(BIO_CACHE_QOS_ENABLE.first));
    AddIntConf(BIO_CACHE_QOS_WATER_LEVEL, VIntRange::Create(BIO_CACHE_QOS_WATER_LEVEL.first, NO_1, NO_100));
    AddIntConf(WCACHE_EVICT_WATER_LEVEL, VIntRange::Create(WCACHE_EVICT_WATER_LEVEL.first, 0, NO_100));
    AddIntConf(WCACHE_DISK_EVICT_WATER_LEVEL, VIntRange::Create(WCACHE_DISK_EVICT_WATER_LEVEL.first, 0, NO_100));
    AddIntConf(RCACHE_EVICT_WATER_LEVEL, VIntRange::Create(RCACHE_EVICT_WATER_LEVEL.first, 0, NO_100));
    AddIntConf(WCACHE_PARTITION_COUNT, VIntRange::Create(WCACHE_PARTITION_COUNT.first, NO_1, NO_64));
    AddIntConf(WCACHE_COMPACTION_THRESHOLD, VIntRange::Create(WCACHE_COMPACTION_THRESHOLD.first, NO_10, NO_90));
    AddStrConf(MEM_READ_WRITE_RATIO, VStrRatio::Create(MEM_READ_WRITE_RATIO.first));
    AddStrConf(DISK_READ_WRITE_RATIO, VStrRatio::Create(DISK_READ_WRITE_RATIO.first));
    AddStrConf(BIO_CLI_TOOLS_ENABLE, VStrBoolRange::Create(BIO_CLI_TOOLS_ENABLE.first));

    AddStrConf(WORK_SCENE, VStrEnum::Create(WORK_SCENE.first, "none||bigdata"));
    AddIntConf(WORK_IO_ALIGNSIZE, VIntRange::Create(WORK_IO_ALIGNSIZE.first, NO_1, NO_4194304));
    AddIntConf(WORK_IO_TIMEOUT, VIntRange::Create(WORK_IO_TIMEOUT.first, NO_60, NO_300));
    AddIntConf(WORK_NET_TIMEOUT, VIntRange::Create(WORK_NET_TIMEOUT.first, NO_16, NO_128));
    AddIntConf(BATCH_GET_THREAD_NUM, VIntRange::Create(BATCH_GET_THREAD_NUM.first, NO_8, NO_512));
    AddIntConf(BDM_BATCH_READ_WINDOW_KEYS, VIntRange::Create(BDM_BATCH_READ_WINDOW_KEYS.first, NO_1, NO_1024));
    AddIntConf(BDM_BATCH_READ_WINDOW_BYTES_MB, VIntRange::Create(BDM_BATCH_READ_WINDOW_BYTES_MB.first, NO_1, NO_1024));
    AddIntConf(BATCH_READ_PIPELINE_DEPTH, VIntRange::Create(BATCH_READ_PIPELINE_DEPTH.first, NO_1, NO_64));
    AddIntConf(BATCH_READ_COPY_WORKERS, VIntRange::Create(BATCH_READ_COPY_WORKERS.first, NO_1, NO_64));
    AddIntConf(BDM_BATCH_READ_TEMP_POOL_MB, VIntRange::Create(BDM_BATCH_READ_TEMP_POOL_MB.first, 0, NO_65535));
    AddStrConf(BATCH_READ_STANDALONE_USE_SCRATCH_POOL,
               VStrBoolRange::Create(BATCH_READ_STANDALONE_USE_SCRATCH_POOL.first));

    /* load cluster manager config */
    AddIntConf(CM_INITIAL_NODE_NUM, VIntRange::Create(CM_INITIAL_NODE_NUM.first, NO_1, NO_256));
    AddIntConf(CM_COPY_NUM, VStrEnum::Create(CM_COPY_NUM.first, "1||2"));
    AddIntConf(CM_PT_NUM, VIntRange::Create(CM_PT_NUM.first, NO_1, NO_8192));
    AddIntConf(CM_NODE_REGISTER_TIMEOUT, VIntRange::Create(CM_NODE_REGISTER_TIMEOUT.first, NO_10, NO_60));
    AddIntConf(CM_NODE_REGISTER_PERM_TIMEOUT, VIntRange::Create(CM_NODE_REGISTER_PERM_TIMEOUT.first, NO_60, NO_600));
    AddStrConf(CM_ZK_HOST, VIpv4PortListValidator::Create(CM_ZK_HOST.first));

    /* load underfs config */
    AddStrConf(UNDERFS_FILE_SYSTEM_TYPE,
               VStrEnum::Create(UNDERFS_FILE_SYSTEM_TYPE.first, "ceph||hdfs||local||shared||none"));
    AddStrConf(UNDERFS_CEPH_CFG_PATH);
    AddStrConf(UNDERFS_CEPH_CLUSTER, VStrNotNull::Create(UNDERFS_CEPH_CLUSTER.first));
    AddStrConf(UNDERFS_CEPH_USER, VStrNotNull::Create(UNDERFS_CEPH_USER.first));
    AddStrConf(UNDERFS_CEPH_POOL, VStrCephPool::Create(UNDERFS_CEPH_POOL.first));
    AddStrConf(UNDERFS_HDFS_NAMENODE);
    AddStrConf(UNDERFS_HDFS_WORKING_PATH);
    AddStrConf(UNDERFS_ROOT_PATH);
    AddIntConf(UNDERFS_LOCAL_CAPACITY_GB, VIntRange::Create(UNDERFS_LOCAL_CAPACITY_GB.first, 0, INT32_MAX));
    AddStrConf(UNDERFS_EVICTION_POLICY, VStrEnum::Create(UNDERFS_EVICTION_POLICY.first, "lru"));
    AddIntConf(UNDERFS_HIGH_WATER_LEVEL, VIntRange::Create(UNDERFS_HIGH_WATER_LEVEL.first, 1, NO_100));
    AddIntConf(UNDERFS_CHECK_INTERVAL, VIntRange::Create(UNDERFS_CHECK_INTERVAL.first, 1, MAX_LOCAL_CHECK_INTERVAL));
    AddIntConf(UNDERFS_BATCH_READ_WORKER_NUM, VIntRange::Create(UNDERFS_BATCH_READ_WORKER_NUM.first, NO_1, NO_64));

    /* load net config for security */
    AddStrConf(NET_TLS_ENABLE_SWITCH, VStrBoolRange::Create(NET_TLS_ENABLE_SWITCH.first));
    AddStrConf(NET_TLS_CA_CERT_PATH);
    AddStrConf(NET_TLS_CA_CRL_PATH);
    AddStrConf(NET_TLS_SERVER_CERT_PATH);
    AddStrConf(NET_TLS_SERVER_KEY_PATH);
    AddStrConf(NET_TLS_SERVER_KEY_PASS_PATH);
    AddStrConf(NET_TLS_SERVER_DECRYPTER_PATH);
    AddStrConf(NET_TLS_SERVER_SSL_LIB_DIR);

    /* load prometheus config */
    AddStrConf(PROMETHEUS_ENABLE, VStrBoolRange::Create(PROMETHEUS_ENABLE.first));
    AddStrConf(PROMETHEUS_LISTEN_ADDRESS, VIpv4PortValidator::Create(PROMETHEUS_LISTEN_ADDRESS.first));
    AddIntConf(PROMETHEUS_SCRAPE_INTERVAL_SEC, VIntRange::Create(PROMETHEUS_SCRAPE_INTERVAL_SEC.first, NO_2, NO_8192));
}

BResult BioConfig::AutoConfAfterLoadFromFile(const ConfigurationPtr &conf)
{
    auto ret = AutoConfigNet(conf);
    ChkTrueNot(ret == BIO_OK, ret);

    ret = AutoConfigUnderFs(conf);
    ChkTrueNot(ret == BIO_OK, ret);

    ret = AutoConfigDaemon(conf);
    ChkTrueNot(ret == BIO_OK, ret);

    ret = AutoConfigCm(conf);
    ChkTrueNot(ret == BIO_OK, ret);

    ret = AutoConfigClient(conf);
    ChkTrueNot(ret == BIO_OK, ret);

    return ret;
}

BResult BioConfig::AutoConfigNet(const ConfigurationPtr &conf)
{
    /* auto config cm port and ip mask */
    mNetConfig.netSegmentSize = conf->GetInt(NET_SEGMENT_SIZE.first);
    mNetConfig.dataIpMask = conf->GetStr(NET_DATA_IP_MASK.first);
    mNetConfig.dataPort = conf->GetInt(NET_DATA_PORT.first);

    /* fetch ip from ip mask, example:x.x.x.x/24 to x.x.x.x */
    std::vector<std::string> goodIps;
    if (!IpUtil::FilterIpByMask(mNetConfig.dataIpMask, goodIps) || goodIps.empty()) {
        BIO_LOG_STD_ERR("Failed to find ip with ip mask " << mNetConfig.dataIpMask);
        return BIO_ERR;
    }
    mNetConfig.dataIp = std::move(goodIps[0]);

    mNetConfig.isRpcBusyLoop = conf->GetStr(NET_RPC_DATA_BUSY_POLL_MODE.first) == "true";
    mNetConfig.rpcDataWorkersCnt = conf->GetInt(NET_RPC_DATA_WORKERS_COUNT.first);

    mNetConfig.isIpcBusyLoop = conf->GetStr(NET_IPC_DATA_BUSY_POLL_MODE.first) == "true";
    mNetConfig.ipcDataWorkersCnt = conf->GetInt(NET_IPC_DATA_WORKERS_COUNT.first);

    mNetConfig.enableTls = conf->GetStr(NET_TLS_ENABLE_SWITCH.first) == "true";
    mNetConfig.tlsCaCertPath = conf->GetStr(NET_TLS_CA_CERT_PATH.first);
    mNetConfig.tlsCaCrlPath = conf->GetStr(NET_TLS_CA_CRL_PATH.first);
    mNetConfig.tlsServerCertPath = conf->GetStr(NET_TLS_SERVER_CERT_PATH.first);
    mNetConfig.tlsServerKeyPath = conf->GetStr(NET_TLS_SERVER_KEY_PATH.first);
    mNetConfig.tlsServerKeyPassPath = conf->GetStr(NET_TLS_SERVER_KEY_PASS_PATH.first);
    mNetConfig.decrypterLibPath = conf->GetStr(NET_TLS_SERVER_DECRYPTER_PATH.first);
    mNetConfig.opensslLibDir = conf->GetStr(NET_TLS_SERVER_SSL_LIB_DIR.first);
    if (mNetConfig.enableTls) {
        bool checkCaPath = FileUtil::CanonicalPath(mNetConfig.tlsCaCertPath) &&
                           FileUtil::CanonicalPath(mNetConfig.tlsServerCertPath) &&
                           FileUtil::CanonicalPath(mNetConfig.tlsServerKeyPath);
        if (!checkCaPath) {
            BIO_LOG_STD_ERR("Invalid ca path.");
            return BIO_ERR;
        }

        if (!mNetConfig.tlsCaCrlPath.empty()) {
            if (!FileUtil::CanonicalPath(mNetConfig.tlsCaCrlPath)) {
                BIO_LOG_STD_ERR("Invalid crl path.");
                return BIO_ERR;
            }
        }

        if (!mNetConfig.tlsServerKeyPassPath.empty()) {
            if (!FileUtil::CanonicalPath(mNetConfig.tlsServerKeyPassPath)) {
                BIO_LOG_STD_ERR("Invalid key password path.");
                return BIO_ERR;
            }
        }

        if (!mNetConfig.decrypterLibPath.empty()) {
            if (!FileUtil::CanonicalPath(mNetConfig.decrypterLibPath)) {
                BIO_LOG_STD_ERR("Invalid decrypter Lib Path.");
                return BIO_ERR;
            }
        }
    }

    std::string protocol = conf->GetStr(NET_DATA_PROTOCOL.first);
    if (protocol == "rdma") {
        mNetConfig.protocol = 0;
    } else if (protocol == "tcp") {
        mNetConfig.protocol = 1;
    } else {
        BIO_LOG_STD_ERR("Invalid configuration with protocol items: " << protocol);
        mNetConfig.protocol = NO_255;
    }

    mNetConfig.handleRequestThreadNum = conf->GetInt(NET_RECV_REQUEST_HANDLE_THREAD_NUM.first);
    mNetConfig.handleRequestQueueSize = conf->GetInt(NET_RECV_REQUEST_HANDLE_QUEUE_SIZE.first);

    return BIO_OK;
}

BResult BioConfig::AutoConfigCm(const ConfigurationPtr &conf)
{
    mCmConfig.initialNodeNum = conf->GetInt(CM_INITIAL_NODE_NUM.first);
    mCmConfig.copyNum = conf->GetInt(CM_COPY_NUM.first);
    mCmConfig.nodeNum = NO_256;
    mCmConfig.ptNum = conf->GetInt(CM_PT_NUM.first);
    mCmConfig.registeredTimeoutSec = conf->GetInt(CM_NODE_REGISTER_TIMEOUT.first);
    mCmConfig.registeredPermTimeoutSec = conf->GetInt(CM_NODE_REGISTER_PERM_TIMEOUT.first);
    mCmConfig.groupId = NO_U64_0;
    mCmConfig.zkHost = conf->GetStr(CM_ZK_HOST.first);
    return BIO_OK;
}

BResult BioConfig::AutoConfigDaemon(const ConfigurationPtr &conf)
{
    auto ret = AutoConfigDaemonLogAndOther(conf);
    ChkTrueNot(ret == BIO_OK, ret);

    ret = AutoConfigDaemonCache(conf);
    ChkTrueNot(ret == BIO_OK, ret);

    ret = AutoConfigDaemonDisk(conf);
    ChkTrueNot(ret == BIO_OK, ret);

    return ret;
}

BResult BioConfig::AutoConfigDaemonLogAndOther(const ConfigurationPtr &conf)
{
    mDaemonConfig.logPath = conf->GetStr(LOG_PATH.first);
    auto logLevel = conf->GetStr(LOG_LEVEL.first);
    if (logLevel == "trace") {
        mDaemonConfig.logLevel = BIOLOG_LEVEL_TRACE;
    } else if (logLevel == "debug") {
        mDaemonConfig.logLevel = BIOLOG_LEVEL_DEBUG;
    } else if (logLevel == "info") {
        mDaemonConfig.logLevel = BIOLOG_LEVEL_INFO;
    } else if (logLevel == "warn") {
        mDaemonConfig.logLevel = BIOLOG_LEVEL_WARN;
    } else if (logLevel == "error") {
        mDaemonConfig.logLevel = BIOLOG_LEVEL_ERROR;
    } else {
        BIO_LOG_STD_ERR("Failed to load daemon log level config, invalid level " << logLevel);
        return BIO_ERR;
    }

    mDaemonConfig.enableCrc = conf->GetStr(DATA_CRC_ENABLE.first) == "true";
    mDaemonConfig.enableTrace = conf->GetStr(BIO_TRACE_ENABLE.first) == "true";
    mDaemonConfig.enableQos = conf->GetStr(BIO_CACHE_QOS_ENABLE.first) == "true";
    mDaemonConfig.enableCli = conf->GetStr(BIO_CLI_TOOLS_ENABLE.first) == "true";
    mDaemonConfig.enablePrometheus = conf->GetStr(PROMETHEUS_ENABLE.first) == "true";
    mDaemonConfig.listenAddress = conf->GetStr(PROMETHEUS_LISTEN_ADDRESS.first);
    mDaemonConfig.scrapeIntervalSec = static_cast<uint32_t>(conf->GetInt(PROMETHEUS_SCRAPE_INTERVAL_SEC.first));

    std::string scene = conf->GetStr(WORK_SCENE.first);
    if (scene == "none") {
        mDaemonConfig.workScene = 0;
    } else if (scene == "bigdata") {
        mDaemonConfig.workScene = NO_1;
    } else {
        BIO_LOG_STD_ERR("Invalid configuration with scene items: " << scene);
        return BIO_INVALID_PARAM;
    }

    return BIO_OK;
}

BResult BioConfig::AutoConfigDaemonCache(const ConfigurationPtr &conf)
{
    // The value range of related parameters is verified during configuration parsing.
    mDaemonConfig.workIoAlignSize = static_cast<uint32_t>(conf->GetInt(WORK_IO_ALIGNSIZE.first));
    mDaemonConfig.workIoTimeOut = static_cast<uint32_t>(conf->GetInt(WORK_IO_TIMEOUT.first));
    mDaemonConfig.workNetTimeOut = static_cast<uint32_t>(conf->GetInt(WORK_NET_TIMEOUT.first));
    mDaemonConfig.batchGetThreadNum = static_cast<uint32_t>(conf->GetInt(BATCH_GET_THREAD_NUM.first));
    mDaemonConfig.bdmBatchReadWindowKeys = static_cast<uint32_t>(conf->GetInt(BDM_BATCH_READ_WINDOW_KEYS.first));
    mDaemonConfig.bdmBatchReadWindowBytesMb = static_cast<uint32_t>(conf->GetInt(BDM_BATCH_READ_WINDOW_BYTES_MB.first));
    mDaemonConfig.batchReadPipelineDepth = static_cast<uint32_t>(conf->GetInt(BATCH_READ_PIPELINE_DEPTH.first));
    mDaemonConfig.batchReadCopyWorkers = static_cast<uint32_t>(conf->GetInt(BATCH_READ_COPY_WORKERS.first));
    mDaemonConfig.bdmBatchReadTempPoolMb = static_cast<uint32_t>(conf->GetInt(BDM_BATCH_READ_TEMP_POOL_MB.first));
    mDaemonConfig.batchReadStandaloneUseScratchPool = conf->GetStr(BATCH_READ_STANDALONE_USE_SCRATCH_POOL.first) ==
                                                      "true";
    mDaemonConfig.underFsBatchReadWorkerNum = static_cast<uint32_t>(conf->GetInt(UNDERFS_BATCH_READ_WORKER_NUM.first));

    mDaemonConfig.segment = static_cast<uint32_t>(conf->GetInt(SEGMENT_SIZE_MB.first) * MB_SIZE);
    mDaemonConfig.sdkPoolSize = static_cast<uint64_t>(conf->GetInt(SDK_MEM_CAPACITY_SIZE_MB.first) * MB_SIZE);
    mDaemonConfig.standaloneDeviceCount = static_cast<uint32_t>(conf->GetInt(STANDALONE_DEVICE_COUNT.first));
    mDaemonConfig.ndsEnabled = conf->GetStr(NDS_ENABLED.first) == "true";
    mDaemonConfig.standaloneForceNewDisk = conf->GetStr(STANDALONE_FORCE_NEW_DISK.first) == "true";
    mDaemonConfig.negotiateDelay = static_cast<uint32_t>(conf->GetInt(BIO_WCACHE_NEGOTIATE_DELAY.first) * NO_1000);
    mDaemonConfig.memCap = static_cast<uint64_t>(conf->GetInt(MEM_CAPACITY_SIZE_GB.first) * GB_SIZE);
    std::string diskMask = conf->GetStr(DISK_CONF_PATH.first);
    StrUtil::StrTrim(diskMask);
    mDaemonConfig.hasDiskCache = !diskMask.empty();
    mDaemonConfig.bdmIoEngine = conf->GetStr(BDM_IO_ENGINE.first);
    mDaemonConfig.bdmIoUringSqpollMode = conf->GetStr(BDM_IO_URING_SQPOLL_MODE.first);
    mDaemonConfig.bdmSyncWorkerNum = static_cast<uint32_t>(conf->GetInt(BDM_SYNC_WORKER_NUM.first));

    uint64_t sysFreeMemCap = GetSysFreeMemCap();
    if (mDaemonConfig.memCap > sysFreeMemCap) {
        BIO_LOG_STD_ERR("Failed to set mem cap " << mDaemonConfig.memCap << ", over system free mem cap "
                                                 << sysFreeMemCap);
        return BIO_ERR;
    }
    mDaemonConfig.wcacheMemEvictLevel = static_cast<uint64_t>(conf->GetInt(WCACHE_EVICT_WATER_LEVEL.first));
    mDaemonConfig.wcacheDiskEvictLevel = static_cast<uint64_t>(conf->GetInt(WCACHE_DISK_EVICT_WATER_LEVEL.first));
    bool underFsEnabled = mUnderFsConfig.underFsType != BIO_UNDERFS_NONE;
    if (!mDaemonConfig.hasDiskCache && !underFsEnabled && mDaemonConfig.wcacheMemEvictLevel == 0) {
        mDaemonConfig.wcacheMemEvictLevel = NO_90;
    }
    mDaemonConfig.rcacheMemEvictLevel = static_cast<uint64_t>(conf->GetInt(RCACHE_EVICT_WATER_LEVEL.first));
    mDaemonConfig.rcacheDiskEvictLevel = static_cast<uint64_t>(conf->GetInt(RCACHE_EVICT_WATER_LEVEL.first));
    std::vector<std::string> ratios;
    mDaemonConfig.memReadWriteRatio = conf->GetStr(MEM_READ_WRITE_RATIO.first);
    StrUtil::Split(mDaemonConfig.memReadWriteRatio, ":", ratios);
    StrUtil::StrToLong(ratios[0], mDaemonConfig.memReadRatio);
    StrUtil::StrToLong(ratios[NO_1], mDaemonConfig.memWriteRatio);
    mDaemonConfig.enableRCache = mDaemonConfig.memReadRatio > 0;

    ratios.clear();
    mDaemonConfig.diskReadWriteRatio = conf->GetStr(DISK_READ_WRITE_RATIO.first);
    StrUtil::Split(mDaemonConfig.diskReadWriteRatio, ":", ratios);
    StrUtil::StrToLong(ratios[0], mDaemonConfig.diskReadRatio);
    StrUtil::StrToLong(ratios[NO_1], mDaemonConfig.diskWriteRatio);
    if (mDaemonConfig.memCap == 0) {
        LOG_INFO("This server config  memory is 0, disk config is invalid , server can not join pt.");
    }

    return AutoConfigQos(conf);
}

BResult BioConfig::AutoConfigQos(const ConfigurationPtr &conf)
{
    mDaemonConfig.qosWaterLevel =
        std::min<uint32_t>(static_cast<uint32_t>(conf->GetInt(BIO_CACHE_QOS_WATER_LEVEL.first)), QOS_MAX_WATER_LEVEL);
    mQosEvictWaterLevelLimit = NO_100;
    if (!mDaemonConfig.enableQos) {
        return BIO_OK;
    }

    if (mStandaloneMode) {
        const uint64_t capacity = mDaemonConfig.memCap * mDaemonConfig.memWriteRatio / NO_10;
        // CM configuration is parsed after daemon configuration; use the validated input here.
        const uint64_t ptCount = static_cast<uint64_t>(conf->GetInt(CM_PT_NUM.first));
        const uint64_t segment = mDaemonConfig.segment;
        // Two flows per PT, each with head/tail rounding, plus one spare segment.
        // 1% covers the metadata of the intended roughly 100 KiB and larger objects.
        const uint64_t reserved = (NO_4 * ptCount + 1) * segment + (capacity + NO_100 - 1) / NO_100;
        if (capacity <= reserved) {
            BIO_LOG_STD_ERR("Standalone QoS memory budget cannot fit, wcacheCapacity:"
                            << capacity << ", ptCount:" << ptCount << ", segment:" << segment
                            << ", reserved:" << reserved << ".");
            return BIO_INVALID_PARAM;
        }
        const uint64_t capacityLevel = (capacity - reserved) * NO_100 / capacity;
        mDaemonConfig.qosWaterLevel = std::min<uint32_t>(mDaemonConfig.qosWaterLevel, capacityLevel);
        const uint64_t quota = capacity / NO_100 * mDaemonConfig.qosWaterLevel;
        // Match the 128 MiB quota retry floor and allow one object up to 16 MiB plus rounding.
        const uint64_t refillMargin = (NO_128 + NO_16) * MB_SIZE + segment;
        if (quota < refillMargin) {
            BIO_LOG_STD_ERR("Standalone QoS refill budget cannot fit, wcacheCapacity:"
                            << capacity << ", ptCount:" << ptCount << ", qosWaterLevel:" << mDaemonConfig.qosWaterLevel
                            << ", quota:" << quota << ", required:" << refillMargin << ".");
            return BIO_INVALID_PARAM;
        }
        mQosEvictWaterLevelLimit = (quota - refillMargin) * NO_100 / capacity;
    }
    const uint64_t percentLimit = mDaemonConfig.qosWaterLevel > NO_5 ? mDaemonConfig.qosWaterLevel - NO_5 : 0;
    mQosEvictWaterLevelLimit = std::min(mQosEvictWaterLevelLimit, percentLimit);
    mDaemonConfig.wcacheMemEvictLevel = std::min(mDaemonConfig.wcacheMemEvictLevel, mQosEvictWaterLevelLimit);
    return BIO_OK;
}

BResult BioConfig::AutoConfigDaemonDisk(const ConfigurationPtr &conf)
{
    std::string diskMask = conf->GetStr(DISK_CONF_PATH.first);
    StrUtil::StrTrim(diskMask);
    if (!mDaemonConfig.hasDiskCache) {
        mDaemonConfig.diskList.clear();
        mDaemonConfig.diskCaps.clear();
        mDaemonConfig.diskPhysicalCaps.clear();
        LOG_INFO("Disk cache is disabled, skip disk config.");
        return BIO_OK;
    }

    StrUtil::Split(diskMask, ":", mDaemonConfig.diskList);
    if (mDaemonConfig.diskList.size() > DISK_PATH_CONFIG_MAX_NUM) {
        BIO_LOG_STD_ERR("Failed to split disk path, number of paths cannot exceed " << DISK_PATH_CONFIG_MAX_NUM << ". "
                                                                                    << diskMask);
        return BIO_ERR;
    }
    bool useStandaloneVirtualDisks = mStandaloneMode && mDaemonConfig.standaloneDeviceCount != 0;
    if (useStandaloneVirtualDisks && mDaemonConfig.diskList.size() > DEVICE_SIZE) {
        BIO_LOG_STD_ERR("Standalone virtual disk path num limit:" << DEVICE_SIZE << ", input:"
                                                                  << mDaemonConfig.diskList.size() << ".");
        return BIO_ERR;
    }

    std::set<dev_t> virtualDiskIds;
    for (std::string &diskPath : mDaemonConfig.diskList) {
        if (!FileUtil::CanonicalPath(diskPath)) {
            BIO_LOG_STD_ERR("Disk path not exist, value " << diskPath);
            return BIO_ERR;
        }
        std::string reason;
        if (!FileUtil::ValidateRawDisk(diskPath, reason)) {
            BIO_LOG_STD_ERR("Disk path is not available for raw cache, value " << diskPath << ", reason: " << reason);
            return BIO_ERR;
        }
        if (useStandaloneVirtualDisks) {
            struct stat diskStat {
            };
            if (stat(diskPath.c_str(), &diskStat) != 0) {
                int32_t statError = errno;
                BIO_LOG_STD_ERR(
                    "UBSIO initial block-device metadata access failed, path:"
                    << diskPath << ", operation:stat, errno:" << statError << ", reason:" << std::strerror(statError)
                    << ". Possible causes: the device path disappeared or is not visible in the current mount "
                       "namespace, "
                       "path traversal/stat permission is denied, or an LSM policy blocks metadata access.");
                return BIO_ERR;
            }
            if (!virtualDiskIds.insert(diskStat.st_rdev).second) {
                BIO_LOG_STD_ERR("Duplicate standalone virtual block device, value " << diskPath << ".");
                return BIO_ERR;
            }
        }

        std::string failedOperation;
        int32_t capacityProbeError = 0;
        int64_t diskCapacity = FileUtil::GetDiskCapacityWithDiagnostics(diskPath, failedOperation, capacityProbeError);
        if (useStandaloneVirtualDisks && diskCapacity <= 0) {
            BIO_LOG_STD_ERR(
                "UBSIO initial raw block-device capacity probe failed, path:"
                << diskPath << ", operation:" << (failedOperation.empty() ? "capacity-validation" : failedOperation)
                << ", errno:" << capacityProbeError << ", reason:"
                << (capacityProbeError == 0 ? "device returned a zero capacity" : std::strerror(capacityProbeError))
                << ". The probe requires open(O_RDWR|O_SYNC) followed by lseek(SEEK_END). Possible causes: missing "
                   "read/write permission, container devices-cgroup or runtime device-policy denial, LSM denial, a "
                   "read-only/not-exposed/removed device, or a device that does not support seek.");
            return BIO_ERR;
        }
        mDaemonConfig.diskCaps.emplace_back(diskCapacity);
        mDaemonConfig.diskPhysicalCaps.emplace_back(diskCapacity);
    }

    if (mDaemonConfig.diskCaps.size() == 0) {
        mDaemonConfig.memCap = 0;
        LOG_INFO("This server config disk is null, memory reset to 0, server can not join pt.");
        return BIO_OK;
    }

    if (mDaemonConfig.diskCaps.size() > DISK_PATH_CONFIG_MAX_NUM) {
        BIO_LOG_STD_ERR("Disk path num limit:" << DISK_PATH_CONFIG_MAX_NUM
                                               << ", input:" << mDaemonConfig.diskCaps.size());
        return BIO_ERR;
    }

    if (mDaemonConfig.diskPhysicalCaps.size() != mDaemonConfig.diskList.size()) {
        BIO_LOG_STD_ERR("Standalone physical disk capacity config is inconsistent, disk path num:"
                        << mDaemonConfig.diskList.size()
                        << ", physical cap num:" << mDaemonConfig.diskPhysicalCaps.size() << ".");
        return BIO_ERR;
    }

    return BIO_OK;
}

BResult BioConfig::AutoConfigClient(const ConfigurationPtr &conf)
{
    mClientConfig.localMrSize = NO_512 * MB_SIZE;
    return BIO_OK;
}

BResult BioConfig::AutoConfigUnderFs(const ConfigurationPtr &conf)
{
    const auto name = conf->GetStr(UNDERFS_FILE_SYSTEM_TYPE.first);
    const auto type = ParseUnderFsType(name);
    if (type == BIO_UNDERFS_BUTT) {
        BIO_LOG_STD_ERR("Invalid UnderFS type:" << name);
        return BIO_ERR;
    }
    mUnderFsConfig.underFsType = type;
    mUnderFsConfig.cephConfig.cfgPath = conf->GetStr(UNDERFS_CEPH_CFG_PATH.first);
    if (mUnderFsConfig.underFsType == BIO_UNDERFS_CEPH) {
        if (!FileUtil::CanonicalPath(mUnderFsConfig.cephConfig.cfgPath)) {
            BIO_LOG_STD_ERR("Ceph config path not exist, value:" << mUnderFsConfig.cephConfig.cfgPath);
            return BIO_ERR;
        }
    }
    mUnderFsConfig.cephConfig.cluster = conf->GetStr(UNDERFS_CEPH_CLUSTER.first);
    mUnderFsConfig.cephConfig.user = conf->GetStr(UNDERFS_CEPH_USER.first);
    mUnderFsConfig.hdfsConfig.nameNode = conf->GetStr(UNDERFS_HDFS_NAMENODE.first);
    mUnderFsConfig.hdfsConfig.workingPath = conf->GetStr(UNDERFS_HDFS_WORKING_PATH.first);
    mUnderFsConfig.localConfig.rootPath = conf->GetStr(UNDERFS_ROOT_PATH.first);
    auto &local = mUnderFsConfig.localConfig;
    local.evictionPolicy = ParseFileEvictionPolicy(conf->GetStr(UNDERFS_EVICTION_POLICY.first).c_str());
    local.capacityInGb = static_cast<uint32_t>(conf->GetInt(UNDERFS_LOCAL_CAPACITY_GB.first));
    local.highWaterLevel = static_cast<uint32_t>(conf->GetInt(UNDERFS_HIGH_WATER_LEVEL.first));
    local.checkIntervalSeconds = static_cast<uint32_t>(conf->GetInt(UNDERFS_CHECK_INTERVAL.first));
    if (UNLIKELY(local.evictionPolicy != FileEvictionPolicyType::LRU)) {
        LOG_ERROR("Invalid UnderFS eviction policy: require lru.");
        return BIO_INVALID_PARAM;
    }
    if (type == BIO_UNDERFS_LOCAL || type == BIO_UNDERFS_SHARED) {
        if (UNLIKELY(!FileUtil::CanonicalPath(mUnderFsConfig.localConfig.rootPath))) {
            LOG_ERROR("UnderFS root path does not exist, value:" << mUnderFsConfig.localConfig.rootPath << ".");
            return BIO_ERR;
        }
    }

    std::vector<std::string> idWithPoolNames;
    StrUtil::Split(conf->GetStr(UNDERFS_CEPH_POOL.first), ",", idWithPoolNames);
    for (const auto &idWithPoolName : idWithPoolNames) {
        std::vector<std::string> idAndPoolName;
        StrUtil::Split(idWithPoolName, ":", idAndPoolName);
        long poolId = 0;
        if (StrUtil::StrToLong(idAndPoolName[0], poolId)) {
            mUnderFsConfig.cephConfig.pools.emplace(poolId, idAndPoolName[1]);
        }
    }

    return BIO_OK;
}

void BioConfig::BakFileProcess(const std::string &configPath)
{
    auto dirEndPos = configPath.find_last_of('/');
    std::string homePath = (dirEndPos == std::string::npos) ? "./" : configPath.substr(0, dirEndPos + 1);
    std::string initConfPath = homePath + CONF_INIT_BAK_SUFFIX;
    std::string bakConfPath = homePath + CONF_BAK_SUFFIX;
    std::string currentConfigPath = configPath;
#ifdef DEBUG_UT
    initConfPath = "./" + CONF_INIT_BAK_SUFFIX;
    bakConfPath = "./" + CONF_BAK_SUFFIX;
    currentConfigPath = "./" + CONF_SUFFIX;
    homePath = "./";
#endif
    // 1、.bak.init 表示加盘事务尚未完成（PREPARED），启动时只能丢弃，不能提升为 .bak。
    if (FileUtil::Exist(initConfPath)) {
        LOG_INFO("Discard prepared disk config backup, path:" << initConfPath << ".");
        if (!FileUtil::RemoveFile(initConfPath)) {
            LOG_WARN("Discard prepared disk config backup failed, path:" << initConfPath << ".");
        }
    }

    // 2、只有事务成功后才生成 .bak（COMMITTED），此时才允许 roll-forward。
    if (!FileUtil::Exist(bakConfPath)) {
        return;
    }

    // 3、同目录 rename 原子替换旧配置；目标不存在时同样成立。
    if (!FileUtil::RenameFile(bakConfPath, currentConfigPath)) {
        BIO_LOG_STD_ERR("Replace config with committed backup failed, bak:" << bakConfPath
                                                                            << ", config:" << currentConfigPath << ".");
        return;
    }
    if (!FileUtil::SyncDir(homePath)) {
        BIO_LOG_STD_ERR("Sync config directory after roll-forward failed, path:" << homePath << ".");
    }
}

BResult BioConfig::PrepareLogDirectories()
{
    StrUtil::StrTrim(mDaemonConfig.logPath);
    if (!FileUtil::PrepareDirectory(mDaemonConfig.logPath, LOG_DIR_MODE)) {
        BIO_LOG_STD_ERR("Failed to prepare log directory: " << mDaemonConfig.logPath << ".");
        return BIO_ERR;
    }

    std::string traceDirectory = FileUtil::JoinPath(mDaemonConfig.logPath, "trace");
    if (!FileUtil::PrepareDirectory(traceDirectory, LOG_DIR_MODE)) {
        BIO_LOG_STD_ERR("Failed to prepare trace directory: " << traceDirectory << ".");
        return BIO_ERR;
    }
    return BIO_OK;
}

BResult BioConfig::Initialize()
{
    std::string configPath;
    if (!ResolveConfigPath(configPath)) {
        BIO_LOG_STD_ERR(BIO_CONFIG_ENV << " must be an absolute regular file path, value: " << configPath);
        return BIO_ERR;
    }
    return Initialize(configPath);
}

bool BioConfig::LoadConfigFile(const std::string &path, const ConfigurationPtr &conf) const
{
    KVReader kv;
    if (!Configuration::ReadConf(path, kv) || !conf->ApplyConfigItems(kv)) {
        return false;
    }

    // Check the file itself: an explicit 16 must override the device-based default.
    std::string value;
    if (!kv.GetItem(BDM_SYNC_WORKER_NUM.first, value)) {
        const int32_t deviceCount = conf->GetInt(STANDALONE_DEVICE_COUNT.first);
        int32_t workers = BDM_SYNC_WORKER_NUM.second;
        if (mStandaloneMode && deviceCount > 0) {
            workers = deviceCount == 1 ? NO_32 : std::max(NO_8, std::min(NO_16, NO_64 / deviceCount));
        }
        conf->Set(BDM_SYNC_WORKER_NUM.first, workers);
    }
    return true;
}

BResult BioConfig::Initialize(const std::string &configPath)
{
    auto dirEndPos = configPath.find_last_of('/');
    std::string homePath = (dirEndPos == std::string::npos) ? "./" : configPath.substr(0, dirEndPos + 1);
    mConfigPath = configPath;
    mConfigBakPath = homePath + CONF_BAK_SUFFIX;
    mConfigBakInitPath = homePath + CONF_INIT_BAK_SUFFIX;
    mConfigLockPath = configPath + ".lock";
    BakFileProcess(configPath);
    if (mInited) {
        return BIO_OK;
    }

    ConfigurationPtr conf = Configuration::GetInstance<BioConfig>();
    if (conf.Get() == nullptr) {
        BIO_LOG_STD_ERR("Create config object failed.");
        return BIO_ERR;
    }

    if (!LoadConfigFile(configPath, conf)) {
        BIO_LOG_STD_ERR("Read config file failed: " << configPath << ".");
        return BIO_ERR;
    }

    std::ostringstream ossTmp;
    /* validate based on validation */
    auto errors = conf->Validate();
    if (!errors.empty()) {
        for (auto &item : errors) {
            ossTmp << item << "\n";
        }

        BIO_LOG_STD_ERR("Invalid configuration with un-proper items:\n" << ossTmp.str());
        return BIO_ERR;
    }

    /* auto config something */
    auto ret = AutoConfAfterLoadFromFile(conf);
    if (ret != BIO_OK) {
        BIO_LOG_STD_ERR("Module load config file failed.");
        return BIO_ERR;
    }

    ret = PrepareLogDirectories();
    if (ret != BIO_OK) {
        return BIO_ERR;
    }

    /* validate security setting */
    /* do later */
    std::vector<std::string> moreErrors;
    mInited = true;
    return BIO_OK;
}

void BioConfig::SetStandaloneDeviceInfo(uint32_t deviceId)
{
    mStandaloneDeviceInfo.configured = true;
    mStandaloneDeviceInfo.deviceId = deviceId;
    LOG_INFO("Set standalone device info, deviceId:" << deviceId << ".");
}

BResult BioConfig::UpdateStandaloneDiskCapacity(uint32_t diskId, int64_t capacity)
{
    if (diskId >= mDaemonConfig.diskCaps.size() || capacity <= 0) {
        LOG_ERROR("Invalid standalone disk capacity update, diskId:" << diskId << ", capacity:" << capacity << ".");
        return BIO_INVALID_PARAM;
    }
    mDaemonConfig.diskCaps[diskId] = capacity;
    return BIO_OK;
}

BResult BioConfig::SelectStandaloneDiskByDeviceInfo()
{
    if (!mDaemonConfig.hasDiskCache) {
        LOG_INFO("Disk cache is disabled, skip standalone disk selection.");
        return BIO_OK;
    }

    uint16_t diskNum = static_cast<uint16_t>(mDaemonConfig.diskList.size());
    if (diskNum == 0 || !mStandaloneDeviceInfo.configured) {
        LOG_ERROR(
            "Invalid standalone config, diskNum:"
            << diskNum << ", deviceConfigured:" << mStandaloneDeviceInfo.configured
            << ". Standalone mode requires cache disks and BioSetStandaloneDevice before BioInitialize(STANDALONE).");
        return BIO_INVALID_PARAM;
    }
    if (mDaemonConfig.diskCaps.size() != mDaemonConfig.diskList.size()) {
        LOG_ERROR("Standalone disk config is inconsistent, disk path num:"
                  << mDaemonConfig.diskList.size() << ", disk cap num:" << mDaemonConfig.diskCaps.size() << ".");
        return BIO_ERR;
    }
    if (mDaemonConfig.diskPhysicalCaps.size() != mDaemonConfig.diskList.size()) {
        LOG_ERROR("Standalone physical disk config is inconsistent, disk path num:"
                  << mDaemonConfig.diskList.size() << ", physical cap num:" << mDaemonConfig.diskPhysicalCaps.size()
                  << ".");
        return BIO_ERR;
    }

    return SelectStandaloneVirtualDisks(diskNum);
}

BResult BioConfig::SelectStandaloneVirtualDisks(uint16_t diskNum)
{
    uint32_t deviceCount = mDaemonConfig.standaloneDeviceCount;
    if (deviceCount == 0 || deviceCount > DEVICE_SIZE || mStandaloneDeviceInfo.deviceId >= deviceCount ||
        diskNum > DEVICE_SIZE) {
        LOG_ERROR("Invalid standalone virtual disk input, deviceId:" << mStandaloneDeviceInfo.deviceId
                                                                     << ", deviceCount:" << deviceCount
                                                                     << ", diskPathNum:" << diskNum << ".");
        return BIO_INVALID_PARAM;
    }

    for (uint32_t diskIndex = 0; diskIndex < mDaemonConfig.diskCaps.size(); ++diskIndex) {
        if (mDaemonConfig.diskCaps[diskIndex] <= 0) {
            LOG_ERROR("Invalid standalone virtual disk capacity, diskIndex:"
                      << diskIndex << ", cap:" << mDaemonConfig.diskCaps[diskIndex] << ".");
            return BIO_INVALID_PARAM;
        }
    }

    LOG_INFO("Standalone uses virtual disk regions, deviceId:" << mStandaloneDeviceInfo.deviceId << ", deviceCount:"
                                                               << deviceCount << ", blockDeviceNum:" << diskNum << ".");
    return BIO_OK;
}

BResult BioConfig::LockDiskConfig()
{
    if (mDiskConfigLockFd >= 0) {
        return BIO_OK;
    }
    if (mConfigLockPath.empty()) {
        LOG_ERROR("Lock disk config failed, lock path is empty.");
        return BIO_INNER_ERR;
    }

    int32_t fd = open(mConfigLockPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        LOG_ERROR("Open disk config lock failed, path:" << mConfigLockPath << ", errno:" << errno
                                                        << ", reason:" << strerror(errno) << ".");
        return BIO_INNER_ERR;
    }
    int32_t ret;
    do {
        ret = flock(fd, LOCK_EX);
    } while (ret != 0 && errno == EINTR);
    if (ret != 0) {
        LOG_ERROR("Lock disk config failed, path:" << mConfigLockPath << ", errno:" << errno
                                                   << ", reason:" << strerror(errno) << ".");
        close(fd);
        return BIO_INNER_ERR;
    }
    mDiskConfigLockFd = fd;
    return BIO_OK;
}

void BioConfig::UnlockDiskConfig()
{
    if (mDiskConfigLockFd < 0) {
        return;
    }
    if (flock(mDiskConfigLockFd, LOCK_UN) != 0) {
        LOG_WARN("Unlock disk config failed, path:" << mConfigLockPath << ", errno:" << errno
                                                    << ", reason:" << strerror(errno) << ".");
    }
    close(mDiskConfigLockFd);
    mDiskConfigLockFd = -1;
}

bool BioConfig::FindDiskInConfig(const std::string &configPath, const std::string &diskPath)
{
    std::vector<std::string> lines;
    if (!FileUtil::ReadFile(configPath, lines)) {
        return false;
    }
    int32_t lineIndex = FileUtil::FindTargetLine(lines, "ubsio.disk.path");
    if (lineIndex < 0) {
        return false;
    }
    std::string configKey;
    std::string configValue;
    if (!FileUtil::ParseConfigLine(lines[lineIndex], configKey, configValue) || configKey != "ubsio.disk.path") {
        return false;
    }

    std::vector<std::string> diskPaths;
    StrUtil::Split(configValue, ":", diskPaths);
    for (const auto &configuredPath : diskPaths) {
        size_t begin = configuredPath.find_first_not_of(" \t");
        if (begin == std::string::npos) {
            continue;
        }
        size_t end = configuredPath.find_last_not_of(" \t");
        if (configuredPath.substr(begin, end - begin + 1) == diskPath) {
            return true;
        }
    }
    return false;
}

BResult BioConfig::CreateDiskConfBak(const std::string &diskPath)
{
    if (FindDiskInConfig(mConfigPath, diskPath)) {
        LOG_INFO("Disk path already exists in config file, skip config update, diskPath:" << diskPath << ".");
        return BIO_EXISTS;
    }

    LOG_DEBUG("Start to backup disk config.");
    auto ret = FileUtil::BackUpFile(mConfigPath, mConfigBakInitPath);
    if (UNLIKELY(!ret)) {
        LOG_ERROR("Backup config file failed.");
        return BIO_INNER_ERR;
    }

    BResult res = AddDiskPath(diskPath, mConfigBakInitPath);
    if (UNLIKELY(res != BIO_OK)) {
        LOG_ERROR("Add disk path to config file failed.");
        FileUtil::RemoveFile(mConfigBakInitPath);
        return BIO_INNER_ERR;
    }

    // .bak.init 只表示 PREPARED，等到加盘所有可失败步骤都成功后，
    // 由 CommitDiskConfBak 才把它提升为 .bak（COMMITTED）。
    LOG_DEBUG("Finish to prepare disk config backup.");
    return BIO_OK;
}

BResult BioConfig::CommitDiskConfBak()
{
    LOG_DEBUG("Start to commit disk config backup.");
    auto ret = FileUtil::RenameFile(mConfigBakInitPath, mConfigBakPath);
    if (UNLIKELY(!ret)) {
        LOG_ERROR("Promote prepared disk config backup failed, init:" << mConfigBakInitPath
                                                                      << ", bak:" << mConfigBakPath << ".");
        return BIO_INNER_ERR;
    }

    auto dirEndPos = mConfigPath.find_last_of('/');
    std::string homePath = (dirEndPos == std::string::npos) ? "./" : mConfigPath.substr(0, dirEndPos + 1);
    if (!FileUtil::SyncDir(homePath)) {
        LOG_ERROR("Sync config directory after backup promotion failed, path:" << homePath << ".");
        return BIO_INNER_ERR;
    }

    return ReplaceFile(mConfigPath, mConfigBakPath);
}

void BioConfig::DiscardDiskConfBak()
{
    FileUtil::RemoveFile(mConfigBakInitPath);
    FileUtil::RemoveFile(mConfigBakPath);
}

BResult BioConfig::AddDiskPath(const std::string &diskPath, const std::string &configPath)
{
    LOG_DEBUG("Start to add disk path to config file.");
    std::vector<std::string> lines;
    auto ret = FileUtil::ReadFile(configPath, lines);
    if (UNLIKELY(!ret || lines.empty())) {
        LOG_ERROR("Read config file failed, filePath: " << configPath << " .");
        return BIO_INNER_ERR;
    }

    std::string configKey = "ubsio.disk.path";
    std::string newDiskConfig = ":" + diskPath;
    ret = FileUtil::AppendConfigToLine(lines, configKey, newDiskConfig);
    if (UNLIKELY(!ret)) {
        LOG_ERROR("Append config to line failed, filePath: " << newDiskConfig << ", diskPath: " << diskPath << ".");
        return BIO_INNER_ERR;
    }

    ret = FileUtil::WriteFile(configPath, lines);
    if (UNLIKELY(!ret)) {
        LOG_ERROR("Write config to file failed, filePath: " << newDiskConfig << ", diskPath: " << diskPath << ".");
        return BIO_INNER_ERR;
    }

    LOG_DEBUG("Finish to add disk path to config file.");
    return BIO_OK;
}

BResult BioConfig::ReplaceFile(const std::string &oldFile, const std::string &newFile)
{
    LOG_DEBUG("Start to replace file.");
    // 同目录 rename 原子覆盖已存在的目标文件，避免先 remove 再 rename 留下的空窗。
    if (!FileUtil::RenameFile(newFile, oldFile)) {
        LOG_ERROR("Replace file failed, oldFile: " << oldFile << " , newFile: " << newFile << ".");
        return BIO_INNER_ERR;
    }

    auto dirEndPos = oldFile.find_last_of('/');
    std::string dirPath = (dirEndPos == std::string::npos) ? "./" : oldFile.substr(0, dirEndPos + 1);
    if (!FileUtil::SyncDir(dirPath)) {
        LOG_ERROR("Sync config directory after replace failed, path:" << dirPath << ".");
        return BIO_INNER_ERR;
    }

    LOG_DEBUG("Finish to replace file.");
    return BIO_OK;
}

bool BioConfig::CheckDiskIsExist(std::string &newDiskPath, uint32_t &diskId)
{
    bool isExist = false;
    for (size_t i = 0; i < mDaemonConfig.diskList.size(); ++i) {
        if (mDaemonConfig.diskList[i] == newDiskPath) {
            isExist = true;
            diskId = i;
            return isExist;
        }
    }
    return isExist;
}

void BioConfig::ResizeDaemonConfigDisks(std::string &newDiskPath)
{
    int64_t physicalCapacity = FileUtil::GetDiskCapacity(newDiskPath);
    mDaemonConfig.diskList.emplace_back(newDiskPath);
    mDaemonConfig.diskCaps.emplace_back(physicalCapacity);
    mDaemonConfig.diskPhysicalCaps.emplace_back(physicalCapacity);
}

void BioConfig::AppendDaemonDisk(const std::string &diskPath, int64_t diskCapacity, int64_t physicalCapacity)
{
    mDaemonConfig.diskList.emplace_back(diskPath);
    mDaemonConfig.diskCaps.emplace_back(diskCapacity);
    mDaemonConfig.diskPhysicalCaps.emplace_back(physicalCapacity);
}

BResult BioConfig::GetConfigInfo(BioConfigInfo &info, uint32_t localFileSlotIndex)
{
    if (info.structSize < BioConfigInfoMinSize(info.fields) || info.fields == 0 ||
        (info.fields & ~BIO_CONFIG_SUPPORTED_FIELDS) != 0) {
        return BIO_INVALID_PARAM;
    }
    BioConfigInfo result{};
    result.structSize = std::min<uint32_t>(info.structSize, sizeof(result));
    result.fields = info.fields;
    if ((info.fields & BIO_CONFIG_NDS_ENABLED) != 0) {
        result.ndsEnabled = mStandaloneMode && mDaemonConfig.ndsEnabled && !mDaemonConfig.hasDiskCache &&
                            mUnderFsConfig.underFsType == BIO_UNDERFS_LOCAL;
        if (result.ndsEnabled && localFileSlotIndex < DEVICE_SIZE) {
            result.localFileSlot = static_cast<uint8_t>(localFileSlotIndex + 1);
        }
    }
    if ((info.fields & BIO_CONFIG_UNDERFS_TYPE) != 0) {
        result.underFsType = static_cast<uint32_t>(mUnderFsConfig.underFsType);
        if (result.underFsType >= BIO_UNDERFS_BUTT) {
            return BIO_INNER_ERR;
        }
    }
    return memcpy_s(&info, info.structSize, &result, result.structSize) == EOK ? BIO_OK : BIO_INNER_ERR;
}

void BioConfig::DumpToLog()
{
    ConfigurationPtr conf = Configuration::GetInstance<BioConfig>();
    if (conf.Get() == nullptr) {
        LOG_INFO("Load config object failed");
        return;
    }

    KVReader reader;
    conf->Dump(reader);

    const auto configuredQosLevel = static_cast<uint32_t>(conf->GetInt(BIO_CACHE_QOS_WATER_LEVEL.first));
    if (mDaemonConfig.enableQos && mDaemonConfig.qosWaterLevel != configuredQosLevel) {
        LOG_WARN("QoS write quota watermark adjusted, configured:"
                 << configuredQosLevel << "%, effective:" << mDaemonConfig.qosWaterLevel
                 << "%, standalone:" << mStandaloneMode << ", memCapacity:" << mDaemonConfig.memCap
                 << ", writeRatio:" << mDaemonConfig.memWriteRatio << ", ptCount:" << mCmConfig.ptNum
                 << ", segment:" << mDaemonConfig.segment << ".");
    }
    const auto configuredEvictLevel = static_cast<uint64_t>(conf->GetInt(WCACHE_EVICT_WATER_LEVEL.first));
    if (mDaemonConfig.wcacheMemEvictLevel != configuredEvictLevel) {
        LOG_WARN("Memory eviction watermark adjusted by cache mode and QoS settings, configured:"
                 << configuredEvictLevel << "%, effective:" << mDaemonConfig.wcacheMemEvictLevel << "%, qosEnabled:"
                 << mDaemonConfig.enableQos << ", qosWaterLevel:" << mDaemonConfig.qosWaterLevel << "%.");
    }

    std::lock_guard<std::mutex> guard(mMutex);
    LOG_INFO("Configuration Dump:");
    for (uint32_t i = 0; i < reader.Size(); i++) {
        std::string key;
        std::string value;
        reader.GetI(i, key, value);
        if (key.find("tls") == std::string::npos && key.find("cfg") == std::string::npos) {
            LOG_INFO("" << key << " = " << value);
        }
    }
    return;
}

uint64_t BioConfig::ModifyConfigEvictWaterLevel(uint8_t tier, uint64_t level)
{
    uint64_t ori;
    if (tier == 0) {
        ori = mDaemonConfig.wcacheMemEvictLevel;
        level = std::min(level, mQosEvictWaterLevelLimit);
        mDaemonConfig.wcacheMemEvictLevel = level;
    } else {
        ori = mDaemonConfig.wcacheDiskEvictLevel;
        mDaemonConfig.wcacheDiskEvictLevel = level;
    }

    LOG_INFO("config changed tier:" << tier << ", wcacheMemEvictLevel, " << ori << " => " << level);
    return ori;
}

std::string BioConfig::ModifyConfigMemReadWriteRatio(const std::string &ratios)
{
    auto ori = mDaemonConfig.memReadWriteRatio;
    mDaemonConfig.memReadWriteRatio = ratios;
    LOG_INFO("config changed:mDaemonConfig.memReadWriteRatio(GB), " << ori << " => " << ratios);
    return ori;
}

std::string BioConfig::ModifyConfigDiskReadWriteRatio(const std::string &ratios)
{
    auto ori = mDaemonConfig.diskReadWriteRatio;
    mDaemonConfig.diskReadWriteRatio = ratios;
    LOG_INFO("config changed:mDaemonConfig.diskReadWriteRatio(GB), " << ori << " => " << ratios);
    return ori;
}
} // namespace bio
} // namespace ock
