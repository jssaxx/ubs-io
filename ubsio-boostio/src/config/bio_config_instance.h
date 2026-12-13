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

#ifndef BOOSTIO_BIO_CONFIG_INSTANCE_H
#define BOOSTIO_BIO_CONFIG_INSTANCE_H

#include "bio_config.h"
#include "bio_err.h"

namespace ock {
namespace bio {
const auto LOG_LEVEL = std::make_pair("bio.log.level", "info");

const auto NET_DATA_PROTOCOL = std::make_pair("bio.net.data.protocol", "tcp");
const auto NET_RPC_DATA_BUSY_POLL_MODE = std::make_pair("bio.net.rpc.data.busy_polling_mode", "false");
const auto NET_RPC_DATA_WORKERS_COUNT = std::make_pair("bio.net.rpc.data.workers_count", 4);
const auto NET_IPC_DATA_BUSY_POLL_MODE = std::make_pair("bio.net.ipc.data.busy_polling_mode", "false");
const auto NET_IPC_DATA_WORKERS_COUNT = std::make_pair("bio.net.ipc.data.workers_count", 4);
const auto NET_DATA_IP_MASK = std::make_pair("bio.net.data.ip_mask", "127.0.0.1/24");
const auto NET_DATA_PORT = std::make_pair("bio.net.data.listen_port", 7201);
const auto NET_SEGMENT_SIZE = std::make_pair("bio.net.data.segment_size", 256);
const auto NET_RECV_REQUEST_HANDLE_THREAD_NUM = std::make_pair("bio.net.request.executor.thread.num", 8);
const auto NET_RECV_REQUEST_HANDLE_QUEUE_SIZE = std::make_pair("bio.net.request.executor.queue.size", 1024);
const auto NET_TLS_ENABLE_SWITCH = std::make_pair("bio.net.tls.enable.switch", "true");
const auto NET_TLS_CA_CERT_PATH = std::make_pair("bio.net.tls.ca.cert.path", "/path/CA/cacert.pem");
const auto NET_TLS_CA_CRL_PATH = std::make_pair("bio.net.tls.ca.crl.path", "");
const auto NET_TLS_SERVER_CERT_PATH = std::make_pair("bio.net.tls.server.cert.path", "/path/server/servercert.pem");
const auto NET_TLS_SERVER_KEY_PATH = std::make_pair("bio.net.tls.server.key.path", "/path/server/serverkey.pem");
const auto NET_TLS_SERVER_KEY_PASS_PATH = std::make_pair("bio.net.tls.server.key.pass.path", "");
const auto NET_TLS_SERVER_DECRYPTER_PATH = std::make_pair("bio.net.tls.server.decrypter.lib.path", "");
const auto NET_TLS_SERVER_SSL_LIB_DIR = std::make_pair("bio.net.tls.server.ssl.lib.dir", "");

const auto CM_INITIAL_NODE_NUM = std::make_pair("bio.cm.initial.nodes_count", 2);
const auto CM_COPY_NUM = std::make_pair("bio.cm.copy_num", 2);
const auto CM_PT_NUM = std::make_pair("bio.cm.pts_count", 16);
const auto CM_ZK_HOST = std::make_pair("bio.cm.zk_host", "127.0.0.1:2181");
const auto CM_NODE_REGISTER_TIMEOUT = std::make_pair("bio.cm.register_timeout_sec", 30);
const auto CM_NODE_REGISTER_PERM_TIMEOUT = std::make_pair("bio.cm.register_perm_timeout_sec", 60);

const auto BIO_TRACE_ENABLE = std::make_pair("bio.trace.enable", "true");

const auto DATA_CRC_ENABLE = std::make_pair("bio.data.crc.enable", "false");

/* kvu 文件块语义模式（原 bio.ssu.* 改名；SSU 设备供给服务不变，仅配置面改名） */
const auto BIO_KVU_FILE_ENABLE = std::make_pair("bio.kvu.file.enable", "false");
const auto BIO_KVU_FILE_DISK_SIZE_MB = std::make_pair("bio.kvu.file.disk.size_mb", 1024);
const auto BIO_KVU_FILE_NS_NUM = std::make_pair("bio.kvu.file.ns_num", 1);
const auto BIO_KVU_FILE_LBA_FORMAT = std::make_pair("bio.kvu.file.lba_format", 512);
const auto BIO_KVU_FILE_ALLOC_STRATEGY = std::make_pair("bio.kvu.file.alloc_strategy", 1);
const auto BIO_KVU_FILE_HOST_NQN = std::make_pair("bio.kvu.file.host_nqn", "");
const auto BIO_KVU_FILE_SRC_EID = std::make_pair("bio.kvu.file.src_eid", "");
/* kvu KV 语义模式开关（KV 直连通道，与 bio.kvu.file.enable 互斥，三模式见设计文档第 3.1 节） */
const auto BIO_KVU_KV_ENABLE = std::make_pair("bio.kvu.kv.enable", "false");

const auto BIO_CACHE_QOS_ENABLE = std::make_pair("bio.cache.qos.enable", "true");

const auto BIO_WCACHE_NEGOTIATE_DELAY = std::make_pair("bio.wcache.negotiate.delay", 100);

const auto SEGMENT_SIZE_MB = std::make_pair("bio.segment.size_in_mb", 4);

const auto MEM_CAPACITY_SIZE_GB = std::make_pair("bio.mem.size_in_gb", 50);

const auto DISK_CONF_PATH = std::make_pair("bio.disk.path", "");
const auto BDM_IO_ENGINE = std::make_pair("bio.bdm.io_engine", "sync");
const auto STANDALONE_DEVICE_COUNT = std::make_pair("bio.standalone.device_count", 0);
const auto SDK_MEM_CAPACITY_SIZE_MB = std::make_pair("bio.sdkmem.size_in_mb", 5120);

const auto WCACHE_EVICT_WATER_LEVEL = std::make_pair("bio.wcache.evict_water_level", 0);

const auto WCACHE_DISK_EVICT_WATER_LEVEL = std::make_pair("bio.wcache.disk_evict_water_level", 100);

const auto RCACHE_EVICT_WATER_LEVEL = std::make_pair("bio.rcache.evict_water_level", 90);

const auto MEM_READ_WRITE_RATIO = std::make_pair("bio.cache.mem_read_write_ratio", "5:5");

const auto DISK_READ_WRITE_RATIO = std::make_pair("bio.cache.disk_read_write_ratio", "5:5");

const auto BIO_CLI_TOOLS_ENABLE = std::make_pair("bio_cli_tools_enable", "false");

const auto WORK_SCENE = std::make_pair("bio.work.scene", "none");
const auto WORK_IO_ALIGNSIZE = std::make_pair("bio.work.io.alignsize", 1);
const auto WORK_IO_TIMEOUT = std::make_pair("bio.work.io.timeout", 60);
const auto WORK_NET_TIMEOUT = std::make_pair("bio.work.net.timeout", 20);
const auto BATCH_GET_THREAD_NUM = std::make_pair("bio.batchget.thread.num", 32);
const auto BDM_BATCH_READ_WINDOW_KEYS = std::make_pair("bio.bdm.batch_read.window_keys", 128);
const auto BDM_BATCH_READ_WINDOW_BYTES_MB = std::make_pair("bio.bdm.batch_read.window_bytes_mb", 64);
const auto BDM_BATCH_READ_PIPELINE_DEPTH = std::make_pair("bio.bdm.batch_read.pipeline_depth", 4);
const auto BDM_BATCH_READ_TEMP_POOL_MB = std::make_pair("bio.bdm.batch_read.temp_pool_mb", 0);
const auto BDM_BATCH_READ_STANDALONE_USE_SCRATCH_POOL =
    std::make_pair("bio.bdm.batch_read.standalone.use_scratch_pool", "true");

const auto WCACHE_PARTITION_COUNT = std::make_pair("bio.wcache.partition_count", 1);
const auto WCACHE_COMPACTION_THRESHOLD = std::make_pair("bio.wcache.compaction_threshold", 30);

/* 默认值 "auto" 为内部哨兵：表示用户未显式配置，由 AutoConfigUnderFs 按 kvu 双开关
 * 推导载体（任一开启 → kvu，双关 → ceph）；用户显式写 auto 会被枚举校验拒绝 */
const auto UNDERFS_FILE_SYSTEM_TYPE = std::make_pair("bio.underfs.file_system_type", "auto");
const auto UNDERFS_CEPH_CFG_PATH = std::make_pair("bio.underfs.ceph.cfg.path", "/etc/ceph/ceph.conf");
const auto UNDERFS_CEPH_CLUSTER = std::make_pair("bio.underfs.ceph.cluster", "ceph");
const auto UNDERFS_CEPH_USER = std::make_pair("bio.underfs.ceph.user", "client.admin");
const auto UNDERFS_CEPH_POOL = std::make_pair("bio.underfs.ceph.pool", "0:jfspool1,1:jfspool2");

const auto UNDERFS_HDFS_NAMENODE = std::make_pair("bio.underfs.hdfs.name_node", "default:0");
const auto UNDERFS_HDFS_WORKING_PATH = std::make_pair("bio.underfs.hdfs.working_path", "/hdfs");

/* Underfs-kvu 配置（3 项；OpenMPDK 模拟器对照参数经外部环境注入） */
const auto UNDERFS_KVU_DEVICE = std::make_pair("bio.underfs.kvu.device", "/dev/kvsim");
const auto UNDERFS_KVU_LIB_PATH = std::make_pair("bio.underfs.kvu.lib_path", "");
const auto UNDERFS_KVU_KEYSPACE = std::make_pair("bio.underfs.kvu.keyspace", "ubsio");

const auto PROMETHEUS_ENABLE = std::make_pair("bio.prometheus.enable", "false");
const auto PROMETHEUS_LISTEN_ADDRESS = std::make_pair("bio.prometheus.exposer", "127.0.0.1:7204");
const auto PROMETHEUS_SCRAPE_INTERVAL_SEC = std::make_pair("bio.prometheus.scrape_interval_sec", 15);

const std::string CONF_INIT_BAK_SUFFIX = "bio.conf.bak.init";
const std::string CONF_BAK_SUFFIX = "bio.conf.bak";
const std::string CONF_SUFFIX = "bio.conf";

class BioConfig;
using BioConfigPtr = Ref<BioConfig>;

class BioConfig : public Configuration {
public:
    struct NetConfig {
        std::string dataIpMask = "127.0.0.1/24";
        std::string dataIp = "127.0.0.1";
        uint32_t netSegmentSize = 64;
        uint16_t dataPort = 7300;
        uint16_t protocol = 1;
        bool isRpcBusyLoop = false;
        uint16_t rpcDataWorkersCnt = 4;
        bool isIpcBusyLoop = false;
        uint16_t ipcDataWorkersCnt = 4;
        uint16_t handleRequestThreadNum = 8;
        uint16_t handleRequestQueueSize = 1024;
        bool enableTls = true;
        std::string tlsCaCertPath = "/path/CA/cacert.pem"; /* CA根证书 */
        std::string tlsCaCrlPath = ""; /* 吊销列表文件，可选，如果无吊销证书可以不设置 */
        std::string tlsServerCertPath = "/path/server/servercert.pem"; /* server工作证书 */
        std::string tlsServerKeyPath = "/path/server/serverkey.pem";   /* server公钥 */
        std::string tlsServerKeyPassPath = "";                         /* server端私钥密文文件 */
        std::string decrypterLibPath = "";                             /* server端解密函数文件 */
        std::string opensslLibDir = "";                                /* openssl lib 目录 */
    };

    struct CmConfig {
        int32_t initialNodeNum = 2;
        int32_t copyNum = NO_2;
        int32_t nodeNum = 2;
        int32_t ptNum = 2;
        int32_t registeredTimeoutSec = 30;
        int32_t registeredPermTimeoutSec = 60;
        int32_t groupId = 0;
        std::string zkHost = "127.0.0.1:2181";
    };

    struct DaemonConfig {
        int32_t logLevel = 0;
        uint32_t negotiateDelay = 100;
        uint32_t segment = 4194304;    // 4MB
        uint64_t memCap = 53687091200; // 50GB
        uint64_t sdkPoolSize = 1024 * 1024 * 1;
        uint64_t wcacheMemEvictLevel = 0;
        uint64_t wcacheDiskEvictLevel = 100;
        uint64_t rcacheMemEvictLevel = 90;
        uint64_t rcacheDiskEvictLevel = 90;
        std::string memReadWriteRatio = "5:5";
        long memReadRatio = 5;
        long memWriteRatio = 5;
        std::string diskReadWriteRatio = "5:5";
        long diskReadRatio = 5;
        long diskWriteRatio = 5;
        std::vector<std::string> diskList;
        std::vector<int64_t> diskCaps;
        std::string bdmIoEngine = "sync";
        uint32_t standaloneDeviceCount = 0;
        uint32_t workScene = 0;
        uint32_t workIoAlignSize = 1;
        uint32_t workIoTimeOut = 60;
        uint32_t workNetTimeOut = 20;
        uint32_t batchGetThreadNum = 32;
        uint32_t bdmBatchReadWindowKeys = 128;
        uint32_t bdmBatchReadWindowBytesMb = 64;
        uint32_t bdmBatchReadPipelineDepth = 4;
        uint32_t bdmBatchReadTempPoolMb = 0;
        bool bdmBatchReadStandaloneUseScratchPool = true;
        bool enableCrc = false;
        bool enableTrace = true;
        bool enableQos = true;
        bool enableKvuFile = false; /* kvu 文件块语义模式（原 enableSsu；默认与配置注册值对齐） */
        bool enableKvuKv = false;   /* kvu KV 语义模式（KV 直连通道，与 enableKvuFile 互斥） */
        uint64_t ssuDiskSizeMb = 1024;
        int32_t ssuNsNum = 1;
        int32_t ssuLbaFormat = 512;
        int32_t ssuAllocStrategy = 1;
        std::string ssuHostNqn;
        std::string ssuSrcEid;
        bool hasDiskCache = true;
        bool enableRCache = true;
        bool enablePrometheus = false;
        bool enableCli = false;
        std::string listenAddress = "127.0.0.1:7204";
        uint32_t scrapeIntervalSec = 15;
        uint32_t wcachePartitionCount = 1;
        uint32_t wcacheCompactionThreshold = 30;
    };

    struct ClientConfig {
        uint64_t localMrSize = 0;
    };

    struct CephConfig {
        std::string cfgPath;
        std::string cluster;
        std::string user;
        std::unordered_map<uint64_t, std::string> pools;
    };

    struct HdfsConfig {
        std::string nameNode;
        std::string workingPath;
    };

    /* Underfs-kvu 配置（3 项 + enable 开关）：lib_path 指向 libkvapi_sim.so（虚拟对象存储，
     * 唯一交付载体）；空则按驱动默认路径搜索。enable 为 KV 语义模式开关（KV 直连通道），
     * 由 bio.kvu.kv.enable 填充，经 C ABI 透传至 underfs 动态库（第 3.1 节） */
    struct KvuConfig {
        /* 设备 URI（虚拟对象存储，仅注册键）。多设备：逗号分隔，如
         * "/dev/kvsim0,/dev/kvsim1"，书写顺序即设备编号；key 按哈希固定落在一块设备 */
        std::string device = "/dev/kvsim";
        std::string libPath;
        std::string keyspace = "ubsio";
        bool enable = false;
    };

    struct UnderFsConfig {
        std::string underFsType;
        CephConfig cephConfig;
        HdfsConfig hdfsConfig;
        KvuConfig kvuConfig;
    };

public:
    static const BioConfigPtr &Instance()
    {
        static auto instance = MakeRef<BioConfig>();
        return instance;
    }

    void BakFileProcess(const std::string &configPath);

    BResult Initialize(const std::string &configPath);

    void LoadDefaultConf() override;

    const NetConfig &GetNetConfig() const noexcept
    {
        return mNetConfig;
    }

    const CmConfig &GetCmConfig() const noexcept
    {
        return mCmConfig;
    }

    const DaemonConfig &GetDaemonConfig() const noexcept
    {
        return mDaemonConfig;
    }

    const ClientConfig &GetClientConfig() const noexcept
    {
        return mClientConfig;
    }

    const UnderFsConfig &GetUnderFsConfig() const noexcept
    {
        return mUnderFsConfig;
    }

    void SetStandaloneDeviceInfo(uint32_t deviceId);

    BResult SelectStandaloneDiskByDeviceInfo();

    void UpdateSsuDiskInfo(const std::vector<std::string> &diskPaths, const std::vector<int64_t> &diskCaps);

    uint32_t GetStandaloneDeviceId() const noexcept
    {
        return mStandaloneDeviceInfo.deviceId;
    }

    uint64_t ModifyConfigEvictWaterLevel(uint8_t tier, uint64_t level);

    std::string ModifyConfigMemReadWriteRatio(const std::string &ratios);

    std::string ModifyConfigDiskReadWriteRatio(const std::string &ratios);

    BResult CreateDiskConfBak(const std::string &diskPath);

    BResult AddDiskPath(const std::string &diskPath, const std::string &configPath);

    BResult ReplaceFile(const std::string &oldFile, const std::string &newFile);

    bool CheckDiskIsExist(std::string &newDiskPath, uint32_t &diskId);

    void ResizeDaemonConfigDisks(std::string &newDiskPath);

private:
    void DumpToLog();

    BResult AutoConfAfterLoadFromFile(const ConfigurationPtr &conf);

    BResult AutoConfigNet(const ConfigurationPtr &conf);

    BResult AutoConfigCm(const ConfigurationPtr &conf);

    BResult AutoConfigDaemon(const ConfigurationPtr &conf);

    BResult AutoConfigDaemonLogAndOther(const ConfigurationPtr &conf);

    BResult AutoConfigDaemonCache(const ConfigurationPtr &conf);

    BResult AutoConfigDaemonDisk(const ConfigurationPtr &conf);

    BResult AutoConfigClient(const ConfigurationPtr &conf);

    BResult AutoConfigUnderFs(const ConfigurationPtr &conf);

    BResult SelectStandaloneDiskLegacy(uint16_t diskNum);

    BResult SelectStandaloneDisksByDeviceCount(uint16_t diskNum);

    BResult ApplyStandaloneDiskSelection(const std::vector<uint32_t> &diskIndexes, uint16_t configuredDiskNum,
                                         const std::string &selectionLog);

private:
    struct StandaloneDeviceInfo {
        bool configured{false};
        uint32_t deviceId{0};
    };

    NetConfig mNetConfig;
    CmConfig mCmConfig;
    DaemonConfig mDaemonConfig;
    ClientConfig mClientConfig;
    UnderFsConfig mUnderFsConfig;
    bool mInited{false};
    uint32_t mStandaloneDiskIndex{0};
    StandaloneDeviceInfo mStandaloneDeviceInfo;
};
} // namespace bio
} // namespace ock
#endif // BOOSTIO_BIO_CONFIG_INSTANCE_H
