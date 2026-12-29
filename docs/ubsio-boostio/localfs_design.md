# LocalFS 对接设计

## 接入方式

LocalFS 复用 KV 接口、WRITE_BACK 下刷和 UnderFS POSIX 文件访问。
Put 将数据写入内存，缓存淘汰时下刷文件，缓存未命中时从文件回源。
在可运行的 standalone 配置上设置 `ubsio.underfs.file_system_type = local` 和 `ubsio.underfs.root_path` 即可启用。
最小配置见[本地文件系统后端示例](../standalone_mode_configuration.md#本地文件系统后端)，完整配置见[单机模式配置表](../standalone_mode_configuration.md#配置表)。

LocalFS 使用按 slot 隔离的缓存目录、进程内文件元数据索引和 LRU 淘汰。
LocalFS 与块设备缓存互斥，部署 local 时将 `ubsio.disk.path` 留空。
LocalFS 文件淘汰在本实例占用超过配置水位时触发。水位默认为实例配额的 90%。
每轮按索引条目数量的 10% 向上取整回收，轮次结束后重新判断水位。内存淘汰按内存配置执行。

## 架构

![LocalFS 对接架构](image/localfs_architecture.png)

## local 与 shared

UnderFS 工厂根据类型创建 LocalSystem 或 SharedSystem，SharedSystem 继承 LocalSystem。
两者复用哈希路径、目录创建和 POSIX 读取。
local 管理文件索引、容量和淘汰，shared 在共享目录保存 value 和 Session。

| 行为 | local | shared |
| --- | --- | --- |
| 实现类 | [LocalSystem](../../ubsio-boostio/src/underfs/local_system.cpp) | `SharedSystem` |
| 目录归属 | 本实例管理分配到的 `slot_<id>` | 由部署方保证相关 rank 可见 `v1` 目录 |
| 文件内容 | `[value][补零][完整 key][11 字节固定尾部]` | `[value][128 字节 Session 槽][14 字节尾部]` |
| 写入方式 | 通过 `O_DIRECT` 向量直写目标 `.kv`，关闭后提交索引 | `mkostemp` 创建临时文件，向量写入 value 和尾部，关闭后用 `rename` 原子发布 |
| 容量管理 | 初始化时按配置设备数均分手动或自动总配额，预留写入空间，按水位回收 | 由共享存储管理容量 |
| 文件定位 | 按原始 key 查询索引，再计算哈希文件名 | 按 key 计算哈希路径 |
| value 偏移与长度 | 从文件偏移 0 开始，Stat 返回 value 长度 | 从文件偏移 0 开始，Stat 返回 value 长度 |
| 执行方式 | 调用线程同步执行，上层控制并发 | 调用线程同步执行，上层控制并发 |
| 上层元数据 | 主动扫描恢复，最终淘汰通知 DELETE | 由共享存储场景的上层元数据管理 |

同一 standalone 槽位分配域中的多个 local 进程共用配置文件和 root_path，
通过 StandaloneSlotLease 申请不同 slot，在各自的 `slot_<id>` 目录管理文件、索引、容量与回收。
`ubsio.standalone.device_count` 指定槽位数量，取值为 1–16，应与使用 LocalFS 的 local_service 进程数一致。
同一分配域使用相同的 `ubsio.standalone.device_count`，各实例按该配置值均分 LocalFS 总配额。
slot 按需分配和释放时，容量分母保持稳定，未启动进程对应的份额保留。
不同容器命名空间中的分配域独立，应使用不同 root_path。

standalone 初始化顺序为申请 slot、初始化并恢复 UnderFS、发布槽位初始化就绪，再初始化后续缓存模块。
LocalFS 初始化失败时释放 slot。正常退出先停止 LocalFS，再释放 slot。
slot 按空闲位置分配，进程重启后恢复当前获分配目录的数据，slot 与 worker/rank 不建立固定映射。
shared 的目录可见性、容量与租户配额由部署方管理。

## 文件格式

local 文件路径为 `root_path/slot_<id>/<SHA-256 前 2 位>/<接下来的 3 位>/<完整 SHA-256>.kv`。
shared 文件路径为 `root_path/<SHA-256 前 2 位>/<接下来的 3 位>/<完整 SHA-256>.kv`。
`LocalFilePack` 编解码追加在 value 后的 key 和固定尾部。
文件布局为 `[value][补零][完整 key][11 字节固定尾部]`。value 从文件偏移 0 开始，key 为 1–256 字节且不含 NUL。
固定尾部整数采用小端字节序。

| 尾部内字节偏移 | 长度 | 内容 |
| --- | --- | --- |
| 0 | 5 | magic：ASCII `UBSIO`，不含 NUL |
| 5 | 2 | `key_len`（uint16），完整 key 的字节长度 |
| 7 | 4 | `value_len`（uint32），value 的字节长度 |

尾部恰好 11 字节，仅包含 magic、key_len 和 value_len。
固定尾部的 value_len 可表示 0–4294967295 字节。超过 UINT32_MAX 的 Put 在文件写入前返回 `BIO_INVALID_PARAM`。
写入时将 `value_len + key_len + 11` 向上对齐到 512 字节。补零区为 0–511 字节，位于 value 与 key 之间。
常驻索引保存 32 位的 value_len 和 16 位的附加长度，附加长度是补零、key 和固定尾部的总长度。两者按 64 位相加得到完整文件长度，用于容量记账。Get 以 value_len 为读取边界，Stat 和 key 扫描返回 value_len。

恢复使用缓冲 I/O 读取文件末尾至多 267 字节，从最后 11 字节解析长度并提取其前的完整 key。
恢复按 11 字节尾部布局校验 magic、key 边界、value 长度、文件总长度及哈希路径。文件总长度可等于 `value_len + key_len + 11` 或其 512 字节对齐后的长度。
写入中断后遗留的 `.kv` 文件参与相同校验。未通过校验的文件移到同目录的 `.corrupt.` 前缀路径，扫描继续恢复其他 key。
读取文件元数据发生 I/O 错误时，初始化返回 `BIO_UFS_IOERR`，该文件保持原路径和内容。

### shared v1 文件格式

value 从偏移 0 开始，后接 128 字节的 Session 槽和 14 字节 footer。Session 从槽首写入，剩余字节补零。空 Session 的长度为 0。

| footer 内字节偏移 | 长度 | 内容 |
| --- | --- | --- |
| 0 | 5 | ASCII `UBSF1` |
| 5 | 8 | 小端 uint64，value 字节数 |
| 13 | 1 | uint8，Session 字节数（0–128） |

普通 Stat 从文件大小扣除 142 字节得到 value 长度。请求 Session 的 Stat 从同一文件描述符读取末尾 142 字节，校验 magic 和长度。写入用一次向量写提交 value 和尾部，短写时续写，最后通过 rename 发布文件。

## 与 Mooncake FilePerKey 的比较

比较对象是 Mooncake 提交 `218f2ffdcf2ec10bca28c44af7ce994b18288cca` 中的
[StorageBackendAdaptor / FilePerKey](https://github.com/kvcache-ai/Mooncake/blob/218f2ffdcf2ec10bca28c44af7ce994b18288cca/mooncake-store/src/storage_backend.cpp#L1008)。
该路径通过 struct_pb 编解码包含完整 key 与 value 的 KVEntry。
LocalFS 同样在文件中保留完整 key，通过 value 在前、元数据在后的布局简化读路径。

| 项目 | Mooncake FilePerKey | LocalFS |
| --- | --- | --- |
| 文件内容 | KVEntry 的 protobuf 编码，包含 key 与 value | 原始 value、补零、完整 key、11 字节固定尾部 |
| 写入数据准备 | ConcatSlicesToString 合并 slices，再 to_pb 生成编码缓冲区 | 写入向量直接引用原始 value 的完整对齐块，末段余量、补零和元数据拼入栈上尾块 |
| 正常读取 | BatchLoad 读取编码内容，from_pb 解析，memcpy 将 value 复制到目标 slice | 按索引确定 value 长度，使用 pread 或 preadv 将主体读入调用方缓冲区 |
| Direct I/O 适配 | use_uring 开启时读文件使用 O_DIRECT；UringFile::read 通过 4096 字节对齐临时缓冲区读取后复制到字符串 | 按 512 字节对齐的请求直接读入调用方缓冲区。仅长度未对齐的大块 local 读取通过 preadv 隔离末尾扇区 |
| 元数据恢复 | ScanMeta 读取完整编码文件并 from_pb 解析 | 每个文件读取尾部至多 267 字节，重建 key、value 长度和容量记账 |

LocalFS 对齐读取直接使用调用方缓冲区。Get 只返回目标 value 范围内的数据，无需反序列化或复制完整对象。
偏移从 0 开始，使 key 长度不影响 value 的对齐；部分读取同样按 value 内偏移定位。
对齐写入通过 `pwritev` 从原始 value 片段和栈上尾块聚集写入，value 复制量最多为末段的 511 字节余量。
恢复读取量受 key 长度上限约束，不随 value 大小增长。

Mooncake 的上述行为可由
[BatchLoad 与 ScanMeta](https://github.com/kvcache-ai/Mooncake/blob/218f2ffdcf2ec10bca28c44af7ce994b18288cca/mooncake-store/src/storage_backend.cpp#L1101) 和
[UringFile::read](https://github.com/kvcache-ai/Mooncake/blob/218f2ffdcf2ec10bca28c44af7ce994b18288cca/mooncake-store/src/uring_file.cpp#L498) 复核。
比较范围为 FilePerKey 的适配层路径；Mooncake 的 Bucket 后端具备直接读取对齐 slice 并调整指针的路径，其行为另有实现。

## 元数据所有权与恢复

`FileEvictionPolicy` 定义文件元数据、引用获取、写入提交和候选选择接口，
`lru_eviction_policy.cpp` 管理索引与队列。
职责划分如下：

| 模块 | 管理内容 |
| --- | --- |
| LocalSystem | 实例配额、正式文件已用字节、在途写入预留与回收目标 |
| FileEvictionPolicy | 常驻文件 map、原子引用计数和 LRU 队列 |
| MemCache | 聚合元数据、文件副本路由和 Master 上报 |

常驻索引为 `原始 key → IndexedFile`。原始 key 由 map 的键持有，条目保存相对目录 leaf、value_len、附加长度、
嵌入式队列节点和原子引用计数；队列节点借用所属 map 的 key。
单次写入与淘汰候选使用独立快照，快照随操作结束释放。
访问文件时按完整 key 计算 SHA-256，计算结果用于本次操作。
初始化加载 libcrypto.so 并解析 SHA256 符号，用于计算 key 的哈希文件名。

LocalSystem 初始化按以下顺序恢复：

1. 创建并打开当前获分配的 `slot_<id>` 数据目录，查询可用空间，校验总配额并确定本实例配额。
2. 在容量锁内确认写入预留为零，通过目录 fd 扫描匹配分片布局的普通 `.kv` 文件。
   读取文件尾部并校验 key、长度和哈希路径，用临时 FileIndex 收集有效文件及总字节数。
   扫描一个分片目录后，将该目录内的损坏文件隔离到 `.corrupt.` 前缀路径。
3. 完整扫描成功后，策略原子接管临时索引，并按 map 遍历顺序逐个头插建立 LRU 队列。
4. 提交本 slot 的已用字节，执行水位检查并启动后台回收线程。standalone 发布槽位初始化就绪。

扫描或策略接管失败时保留已发布的索引和记账。
临时 FileIndex 的生命周期覆盖本次恢复；常驻索引由策略模块持有。
初始候选从尾部向头部的选择顺序与 map 遍历顺序一致，后续 Lookup 命中和 Insert 更新热度。
恢复扫描和 UbsioScanKey 的 LocalFS 快照均只覆盖当前 slot，其他 slot 的文件不进入本进程索引和上层元数据。

## 写入与读取

WCache 的 LocalFS 下刷与 bypass 共用 `PutLocalUnderFS`，由调用方传入 value 的逻辑长度 `length`。`length` 为 0 时直接返回 `BIO_OK`，跳过 UnderFS 写入。
旁路写入和内存下刷使用 WCache 内存层的 slice。磁盘下刷先将 value 复制到 RCache 内存层或临时对齐缓冲区。
内存分片由块基址和块内偏移构成，分片总长度由上游构造 slice 时保证。
WCache 对非空 value 要求分片数大于 0 且小于 `IOV_MAX`，超出范围返回 `BIO_INVALID_PARAM`。通过校验后在栈上按实际分片数分配 `iovec` 并按顺序填充。
WCache 通过 `UfsPutV(key, iovs, iovCount)` 提交只读分片数组。SharedFS 通过 `UfsPut` 或 `UfsPutWithSession` 接收连续 value，并写入 v1 文件格式。

1. `LocalSystem::PutV` 要求 key 有效且 `iovCount < IOV_MAX`，为尾块留出一个系统写入向量。分片数为零时允许 `iovs == nullptr`，其余情况要求数组指针非空。
   LocalSystem 跳过零长度分片，校验每个非空段的首地址及累计长度上限。所有非空段的首地址和除最后一个非空段外的各段长度须按 512 字节对齐。
   参数无效时返回 `BIO_INVALID_PARAM`。校验通过后进入容量准入，已有 key 移到 LRU 热端并返回 `BIO_OK`，保留原 value、容量和引用数。
2. 新 key 以未发布记录插入 map 和 LRU 热端，并持有一个写入引用。
   按固定配额、已用量和在途预留判断能否写入，预留整个新文件长度。
   当前占用超过配置水位或本次写入需要回收额度时，先计入本次预留，释放容量锁后调用 CheckAndEvict 按需回收。准入失败时回滚新条目及本次预留。
3. 预留成功后，LocalFS 按实际写入向量数创建栈数组。每个含完整 512 字节块的分片占一个槽位，按输入顺序直接引用原始数据，尾块另占一个槽位。
   末段余量复制到按 512 字节对齐的栈缓冲区，随后补零，并用 `LocalFilePack::Serialize` 写入完整 key 和 11 字节固定尾部。尾块共占 512 或 1024 字节，空 value 仅提交包含补零和元数据的尾块。
   在容量锁和策略锁外用 `open(O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_DIRECT, 0600)` 直接打开目标 `<hash>.kv`。
   首次 `open` 返回 `ENOENT` 时，通过 `EnsureLeafDirectory` 创建分片目录后重试一次。
   `WriteAndClose` 从偏移 0 开始循环调用 `pwritev`。遇到 `EINTR` 时，以相同偏移和向量重试。发生 512 字节对齐的短写时，按实际写入量推进文件偏移，跳过已写完的段。
   续写位置在段首时直接提交剩余向量，在段内时先用一个栈上的 `iovec` 写完该段剩余字节，再提交后续向量。
   累计写满含尾块的对齐文件长度时写入成功。返回零字节、返回长度未对齐或超过本次待写长度、向量耗尽仍未写满，均记为 `EIO`。`pwritev` 的其他错误保留 `errno`。
   写入结束后关闭文件。写入或关闭失败时，`PutV` 返回 `BIO_UFS_IOERR` 并回滚本次写入。
4. 文件 I/O 成功后，`CommitWrite(key, file)` 在策略元数据锁内完成纯内存提交。
   提交将文件位置、value_len 和附加长度转入占位条目，保留队列位置并释放写入引用。
   LocalSystem 在容量锁内增加已用字节并释放写入预留。
5. 写入预留完成后，缓冲区准备、文件 I/O 或索引提交失败时返回错误。
   `WriteReservation` 析构时对未提交且已创建的目标执行 `unlink`，随后调用 `ReleaseWriteSpace` 移除占位并释放预留。
   WCache 下刷失败时将 slice 放回淘汰队列，由上层重新发起写入。

重复 Put 以 map 中存在 key 为成功条件，包括尚在写入的 key；重复请求只提升热度。
已有 key 路径复用预分配的查找字符串，直接完成容量准入，无需写入缓冲区分配、value 拷贝、序列化、路径哈希或文件 I/O。
Get、Exist 和 Stat 在该 key 首次写入提交前返回 `BIO_NOT_EXISTS`。ScanKeys 的快照仅包含已提交记录。

```mermaid
sequenceDiagram
    participant C as Client
    participant L as LocalSystem
    participant P as LRU / 元数据
    participant F as 本地文件系统
    C->>L: Put
    L->>P: Insert(key)
    alt map 已有 key
        P->>P: Promote，保持 value 和引用数
        P-->>L: BIO_ALREADY_EXISTS
        L-->>C: BIO_OK
    else 新 key
        P->>P: 插入 map 与 LRU 热端，持有写入引用
        P-->>L: BIO_OK
        L->>L: 按缓存额度准入，压力路径查询与回收，预留文件字节
        L->>L: 组装独立的写入向量，末槽指向对齐尾块
        L->>F: open 目标 .kv
        loop 直至写满或写入出错
            L->>F: pwritev(剩余数据, 当前偏移)
        end
        L->>F: close
        opt 文件写入和关闭成功
            L->>P: CommitWrite(key, file)
            P->>P: 提交索引记录并释放写入引用
            P-->>L: 提交结果
        end
        alt 提交成功
            L->>L: 增加已用字节并释放预留
        else 文件 I/O 或索引提交失败
            L->>F: unlink 已创建的目标 .kv
            L->>P: RollbackWrite 移除占位
            L->>L: 释放写入预留
        end
        L-->>C: 写入结果
    end
    C->>L: Get
    L->>P: Lookup(key, reference)
    alt 已提交记录
        P->>P: 获取引用并 Promote
        P-->>L: 文件快照
        L->>L: open + pread 或 preadv，完成后释放引用
        L-->>C: 读取结果
    else 未命中或尚未提交
        P-->>L: BIO_NOT_EXISTS
        L-->>C: BIO_NOT_EXISTS
    end
```

local 的 Get、Exist 和 Stat 在策略元数据锁内定位条目并获取引用，Lookup 命中后立即提升到 LRU 热端。
引用覆盖文件定位后的 open、pread、preadv 或 stat，操作结束时原子释放。
LRU 热度在索引命中时更新；文件访问的返回码由相应接口报告。
Get 要求读满请求长度，GetWithRealLen 输出实际读取长度，进入接口时将输出长度初始化为 0。
local 将读取范围限制在 value_len 内，追加的 key 与尾部不返回给调用方。
非空请求从 value 末尾或其后开始时返回 BIO_READ_EXCEED；跨越 value 末尾时，Get 返回 BIO_READ_EXCEED，
GetWithRealLen 返回 BIO_OK 并输出剩余 value 长度。
shared 按 key 定位 v1 文件，从文件长度扣除固定尾部，以得到的 value 长度为读取边界。

LocalFS 用 `pwritev` 写入 512 字节对齐的向量。SharedFS 用 `pwritev` 写入 value 和尾部。两者均按实际写入量推进偏移，收到 `EINTR` 时重试。
local 和 shared 的实际文件偏移均等于 value 内偏移。local 按 value 边界截断后的实际长度参与对齐判断。
缓冲区地址、实际读取长度和偏移均按 512 字节对齐时，使用 `O_DIRECT` 和 `pread` 直接读入调用方缓冲区。
对于 local，若只有长度未对齐且实际读取长度至少为 4 KiB，使用 `O_DIRECT` 和一次 `preadv` 提交两段缓冲区。
前一段为调用方缓冲区内的完整 512 字节扇区，后一段为独立的 512 字节尾块。
仅将尾块中属于请求范围且实际读到的字节复制到调用方缓冲区，最多复制 511 字节。
例如读取 6 MiB + 256 B 的 value 时，前 6 MiB 直接写入目标，末尾只复制 256 B。
即便末扇区包含补零、key 或文件尾部，这些字节也不会返回。调用方无需为向上取整的长度分配空间。

新增的向量读在文件系统不支持直接打开或直接向量读时回退到缓冲 I/O。
短读只补读未完成部分，已打开的文件在同一描述符上切换为缓冲模式。实际 I/O 错误仍按原接口返回。
其余未对齐请求继续使用缓冲 I/O。此优化不改变文件布局、公共接口或读线程配置。

LocalFS 的底层文件系统须支持 512 字节对齐的直接写入。直接创建或写入最终失败时，返回 `BIO_UFS_IOERR` 并回滚本次写入。
调用返回后，调用方可以复用缓冲区。

LocalFS 的目标 `.kv` 在打开后即在文件系统可见，索引在写满并成功关闭后提交。
`UfsResolveFilePath` 按 key 和 slot 计算路径。NDS 等直接按路径读取的调用方以目标文件写入提交为读取前提。
写入进程重启后，恢复扫描将通过尾部和哈希路径校验的 LocalFS 文件纳入索引。
SharedFS 的多进程读写通过 `mkostemp`、缓冲写入、关闭和 `rename` 在目标路径原子发布完整文件。
WRITE_BACK Put 的完成条件为内存写入完成。

## 引用计数与锁

LRU 队列头部为热端，尾部为冷端。Insert 和 Promote 使用 LinkHead，ColdInsert 使用 LinkTail。
TakeCandidates 从尾部向头部选择候选，跳过仍有引用的条目。

多个读请求可以同时持有同一条目。新 key 从 Insert 到提交或回滚持有一个引用。
重复 Put 只提升已有条目，直接返回成功，保持引用数。
新占位的文件长度为 0，已进入 LRU 队列，由写入引用保护，Lookup 和扫描仅返回已提交记录。
显式删除引用中的 key 返回 `BIO_INNER_RETRY`。

CommitWrite 在文件 I/O 成功后使记录可查询；Remove 从 map 和 LRU 队列移除记录，
返回供文件层删除的快照。
TakeCandidates 在元数据锁内选择引用数为 0 的冷端条目，形成完整快照，
随后直接从 map 和 LRU 队列摘除整批候选，再释放策略锁。
引用数非零的条目被跳过。候选摘除后，查询、遍历和后续候选选择均无法看到该批 key。
候选快照在策略锁外交给文件层处理。

| 锁 | 保护范围 |
| --- | --- |
| 生命周期读写锁 | 数据和元数据调用持读锁，Init、Stop 持写锁 |
| 容量锁 mEvictionMutex | 恢复、配额检查、写入预留、提交记账、回滚及文件删除 |
| 策略元数据锁 | 文件 map、引用获取、LRU 链表结构、写入索引提交、热度更新及候选摘除 |
| 回调锁 | 回调注册、暂存事件投递和直接回调调用 |

嵌套加锁顺序为 `容量锁 → 策略元数据锁`。
容量锁覆盖候选摘除至物理删除完成的区间，串行化该区间内的写入预留。
文件数据读写和写入失败后的 `unlink` 在容量锁和策略锁外执行，索引提交和记账在锁内完成。
显式删除和淘汰的文件删除在策略锁外执行。

每个 LocalSystem 通过原子变量 mEvictionInProgress 控制一次容量检查与淘汰任务。
初始化持有生命周期写锁，在启动后台线程前按固定配额和恢复的已用量完成首次水位检查。
Put 准入压力路径和后台循环共用 CheckAndEvict，先 CAS 获取执行权，再获取容量锁。
已有任务时返回 BIO_INNER_RETRY，不等待容量锁；后台跳过本轮，前台回滚本次新写入并返回上层。
只有获取执行权的调用通过作用域守卫释放标志；错误、停止和提前返回均释放该调用持有的执行权。
原子变量控制任务准入，容量锁继续保护预留、记账和候选摘除后的 key 复用边界。

读写由上层 PT 或 SDK worker 在各自调用线程中执行。
Stop 等待在途调用退出，结束后台水位线程，再释放目录、文件索引及回调资源。
停止后，读写和按 key 的元数据接口返回 `BIO_NOT_READY`；重新初始化执行文件恢复。

## 容量与水位

每个实例仅在初始化时调用一次 `fstatvfs`，读取 slot 目录所在文件系统的当前用户可用字节数 A₀。
块数取 `f_bavail`，块大小优先取 `f_frsize`，为零时使用 `f_bsize`。
总配额 M 由 `ubsio.underfs.local.capacity_in_gb` 决定。

- 自动模式（配置为 0）取 `M = A₀`。
- 正整数配置 G 指定 `M = G × 2³⁰` 字节。必须满足 `M < A₀ × 99 / 100`。
  第一个被拒绝的字节数为 `A₀ - floor(A₀ / 100)`，在总配额均分前校验。

N 为 `ubsio.standalone.device_count`，实例配额 `C = floor(M / N)`。显式配置超限或 C 为零时，
初始化在文件恢复前返回 `BIO_INVALID_PARAM`。槽位按需分配，运行期间 C 固定。
重启时各实例重新读取 A₀，已有文件已占用的空间从 A₀ 中扣除，恢复成功后计入本实例已用量。

U 表示正式文件已用字节，R 表示在途预留，S 表示本次新文件长度，三者均按包含补零和元数据的完整文件长度计算。

| 配置 | 生效行为 |
| --- | --- |
| `ubsio.standalone.device_count` | 容量均分的配置设备数及 slot 分配上限，默认 1，取值 1–16 |
| `ubsio.underfs.local.capacity_in_gb` | 所有 slot 的总配额，单位 GiB，默认 0 表示自动模式 |
| `ubsio.underfs.eviction.high_water_level` | 淘汰水位 H，默认 90，取值 1–100，单位为百分比 |
| `ubsio.underfs.eviction.check_interval_seconds` | 后台检查间隔，默认 10 秒，取值 1–3600 秒 |

每个 LocalSystem 在 `U + R > floor(C × H / 100)` 时启动一轮水位淘汰，等于阈值时保留文件。
例如初始化可用空间为 100 GiB、配置设备数为 1 时，默认 totalCapacity 为 100 GiB，淘汰触发阈值为 90 GiB。
轮次开始时调用 FileEvictionPolicy::Size() 获取当前 map 条目数 K，目标为 `ceil(K / 10)` 个 key；
K 大于零时至少选取一个。K 包含在途写入占位，已摘除候选不计入 K。
LRU 从冷端尽量选满数量目标，跳过引用中的文件；在途新写入由写入引用保护。

每轮结束后重新计算本实例占用。仍超过配置水位时，按当前索引条目数开始下一轮。
达到水位及以下、候选耗尽、停止或本批没有回收进展时结束本次检查。
单轮目标按 key 数量计算，文件大小不同会影响释放的字节数；本次调用中的轮次按实际结果连续推进。
每个实例的写入预留、已用记账和回收目标均由本进程管理。

前台写入按以下规则检查配额。R 仅包含其他在途写入，S 为本次预留。

1. 若 `R + S > C`，即使回收全部已用文件也无法满足本次预留，直接返回 `BIO_UFS_IOERR`。
2. 若 `U + R` 超过水位或 `U + R + S > C`，先预留 S，释放容量锁后进入 CheckAndEvict。
3. 持有容量锁时临时排除本次预留 S，根据水位确定本轮回收数量，根据 `max(0, U + R + S - C)` 确定写入所需回收字节数。
   选择候选直到同时满足数量和字节目标，或达到单批上限。前台每批至多 1024 个文件，后台每批至多 128 个文件。
4. 检查结束后恢复本次预留。回收后仍有 `U + R + S > C` 时返回 `BIO_UFS_IOERR`，写入路径回滚新条目和本次预留。

运行期间可用空间的变化不会调整实例配额或触发额外淘汰。底层文件 I/O 返回 `ENOSPC` 时，本次 Put 返回 `BIO_UFS_IOERR`，
回滚未提交的文件和预留，已完成的淘汰保持生效。

## 淘汰与显式删除

LRU 从冷端选择引用数为 0 的文件，在途新写入由写入引用保护。
LocalSystem 管理本轮剩余 key 数与本次写入字节缺口，策略按数量上限、引用和队列顺序形成完整批次。
文件层通过目录 fd、O_NOFOLLOW 和普通文件检查，逐个删除已摘除的候选。

候选长度在摘除后继续计入 U；物理删除成功或确认文件已不存在后，逐个扣减并发送 DELETE。
删除失败或停止时，未完成候选恢复到索引和 LRU 冷端，其容量记账继续保留。
显式 Delete 调用 Remove，再执行文件删除；失败时通过 ColdInsert(candidate) 恢复记录和查询可见性。

回收范围为本实例索引中的文件。`deletedFileBytes` 统计成功 unlink 的文件长度之和，包含 value、补零和元数据。

前台准入压力和后台水位检查共用以下单批候选摘除与文件删除流程。
CheckAndEvict 的原子执行权覆盖候选回收和配额校验。LocalSystem 在同次调用中分批完成本轮数量目标，
轮次结束后重新判断配置水位。前台额外检查本次写入的配额缺口。
容量锁贯穿配额检查、候选摘除、文件删除与记账。策略元数据锁覆盖候选选择与索引、链表变更。
候选摘除后立即不可查，文件访问与上层回调在策略锁外执行。
删除失败时恢复当前及后续未完成候选，已完成的删除与容量扣减保持生效。

```mermaid
sequenceDiagram
    participant L as LocalSystem
    participant P as LRU / 文件索引
    participant F as POSIX / 文件系统
    participant U as UfsHelper / 上层
    Note over L,F: 后台检查或前台准入压力进入此流程
    L->>L: CheckAndEvict(requiredBytes)，CAS 获取执行权
    alt 已有容量检查与淘汰任务
        L-->>L: 返回 BIO_INNER_RETRY
    else 获得执行权
        Note over L,U: 容量锁贯穿本次检查、候选摘除、删除与记账
        L->>L: 获取容量锁，临时排除本次写入预留
        L->>L: 按固定配额计算水位与写入缺口
        loop 存在本轮数量目标或前台空间缺口
            L->>P: TakeCandidates(limit, keepSelecting)
            P->>P: 持有元数据锁，从尾部向头部选择，跳过引用中的 key
            P->>P: 从 map 和链表摘除整批候选
            P-->>L: 候选快照，释放策略锁
            loop 逐个处理候选
                L->>F: 校验并删除文件
                F-->>L: 删除结果
                alt 删除成功或文件已不存在
                    L->>L: 扣减已用字节，提交当前候选
                    L->>U: DELETE 回调
                else 删除失败或停止
                    break 结束本次检查
                        L->>P: ColdInsert(candidate) 恢复未完成候选到冷端
                        Note over L,U: 保留已完成删除
                        L->>L: 恢复本次预留，释放容量锁与原子执行权
                    end
                end
            end
            L->>L: 完成本轮后重判配置水位，按需开始下一轮
            Note over L,P: 候选耗尽、无回收进展、停止或错误时退出
        end
        L->>L: 前台校验配额，恢复本次预留
        L->>L: 释放容量锁与原子执行权
    end
```

## 上层元数据恢复与删除事件

UBS IO 初始化完成后，MemCache 通过 UbsioScanKey 获取存量元数据。
扫描通过 [Cache::ScanDiskKeys](../../ubsio-boostio/src/cache/cache.cpp) 收集 WCache 的磁盘索引，
再通过一次 UfsScanLocalKeys 获取全部 local 已发布文件索引快照，
按完整 key 合并去重，重复 key 使用 WCache 的记录。
结果一次返回，hasMore 为 false；每条记录包含完整 key 和 64 位 value 长度，长度扣除 local 的 key 与固定尾部。

扫描遍历已发布的索引记录，过滤新占位和已摘除候选，保留 LRU 顺序。
扫描失败返回错误码并清空合并结果。
UfsHelper 使用 free 释放底层扫描快照，上层通过对应的 FreeScanKeyResult 接口释放公开扫描结果。

应用通过 UbsioKvCacheRegisterMetaEventCallback 注册、更新或注销回调。
Cache 将同一个回调交给 WCacheManager 和 local 的 UfsHelper。
local 文件最终淘汰成功或确认已不存在时，UfsHelper 将事件转换为 UBSIO_META_DELETE，携带完整 key 调用回调。
内存下刷属于缓存内部迁移，上层保留对象元数据；WCacheManager 按 UnderFS 配置过滤相应的下刷 DELETE。

[UfsHelper](../../ubsio-boostio/src/underfs/ufs_helper.h) 在回调为空时暂存删除事件，
注册非空回调时按顺序一次投递暂存事件并释放暂存容量。
回调在锁内调用，上层在回调中复制 key 并投递到自身队列，负责聚合元数据清理、Master 上报与重试。
回调执行期间遵守锁顺序，并通过队列将后续 UnderFS 访问移到回调之外。
退出阶段先完成缓存下刷和 local 回收，再排空 WCache reporter；上层完成自身事件队列的排空与停止。

## 接口与返回码

SDK、server、UnderFS 和 bio_common 使用配套构建，libbio_underfs 显式链接 bio_common 与 htracer。
通用加载接口 `UfsPut(key, value, len)` 接收连续 value。LocalFS 将其作为单段输入复用向量写入逻辑，要求非空 value 的首地址按 512 字节对齐。
LocalFS 扩展 `UfsPutV(key, iovs, iovCount)` 接收 `const struct iovec *iovs` 和实际输入分片数 `iovCount`。空 value 可传 `nullptr, 0`。
调用方在同步写入期间保持数组及分片数据有效。LocalFS 只读访问描述符和数据，调用返回后可直接复用输入数组。
调用方与动态加载的 `libbio_underfs.so` 使用同一三参数签名配套构建和部署。
`UfsHelper` 调用 `UfsInitUnderFsConfig`，通过 `UnderFsConfigInfo.localConfig` 一次传入
`rootPath`、`slotIndex`、`deviceCount`、`evictionPolicy`、`checkIntervalSeconds`、`capacityInGb` 和 `highWaterLevel`。
该接口按值接收结构体，复制路径和数值并将策略字符串转换为内部枚举。调用方与 `libbio_underfs.so` 须使用同一版
`underfs_c.h` 编译并配套部署。
LocalFS 的初始化顺序为 `UfsInitUnderFsConfig`、注册元数据回调、`UfsInit`。
`UfsInit` 校验设备数、slot、总配额、淘汰策略、水位和检查间隔，非法值返回 `BIO_INVALID_PARAM`。
evictionPolicy 当前为 `"lru"`，空指针、空字符串和不支持的策略名称均不能通过 local 初始化。
local 初始化加载 UfsPutV、UfsSetLocalMetaEventCallback、UfsScanLocalKeys 和 UfsGetStorageMetrics，并自动启用淘汰。
shared 仅使用 localConfig.rootPath，其他 local 参数不参与 shared 初始化。
shared 按通用 POSIX 接口初始化。local/shared 的通用 List 前缀枚举返回 BIO_ERR，
local 的存量文件 key 通过 UbsioScanKey 返回。主要返回码如下：

| 返回码 | 条件 |
| --- | --- |
| BIO_OK | 对应操作成功 |
| BIO_INVALID_PARAM | key、缓冲区、向量长度、类型或配置参数校验失败 |
| BIO_NOT_READY | 实例未初始化、已停止，或 local 必要扩展缺失 |
| BIO_NOT_EXISTS | 索引查询未命中，或读取的目标文件已不存在 |
| BIO_INNER_RETRY | 已有容量检查与淘汰任务，或条目仍有在途引用；调用方可重试 |
| BIO_ALLOC_FAIL | 扫描快照分配失败 |
| BIO_UFS_IOERR | 文件格式、文件访问、目录独占或容量准入失败 |
| BIO_READ_EXCEED | 要求读满的请求超出 value 范围，或非空请求从 value 末尾及其后开始 |
| BIO_ERR | local/shared 通用 List 前缀枚举请求 |

## 容量与使用量指标

LocalSystem::GetStorageMetrics 返回本实例的容量快照，单位均为字节：

| 字段 | 来源与含义 |
| --- | --- |
| totalCapacity | mCapacityBytes，初始化时确定的总配额除以配置的 ubsio.standalone.device_count，向下取整 |
| usedBytes | 本实例的 mUsedBytes，已提交文件的完整长度之和，包含 value、补零、完整 key 和固定尾部 |

接口在生命周期读锁和容量锁保护下读取这两个字段，不扫描目录，也不查询文件系统容量。
实例配额在初始化时确定。写入提交、删除、淘汰和恢复更新本实例使用量。
淘汰候选在物理删除完成前仍计入 usedBytes。实例未初始化或已停止时返回 BIO_NOT_READY，输出保持不变。
UfsGetStorageMetrics 仅接受 local 类型，空输出指针或其他类型返回 BIO_INVALID_PARAM。

指标通过 UfsGetStorageMetrics、UfsHelper 和 MirrorServer 的现有资源查询接口传递，
分别写入 wCacheDiskCapacity 和 wCacheDiskUsedSize。UbsioGetResourceInfo 将其映射到已有的
diskCap 和 diskUsed，MemCache 沿现有采集与上报链路输出
`memcache_ubs_io_disk_capacity_bytes` 和 `memcache_ubs_io_disk_used_bytes`，并按 rank 聚合。
每个实例只上报自己的额度与使用量，容量分摊使用配置设备数。采集失败按原链路返回错误。
SDK/KV 的公共资源结构保持现有布局，server 与 libbio_underfs 使用包含该扩展的配套构建。

## 观测与验证入口

初始化与恢复的 INFO 日志输出可用字节数、配额模式、总配额、slot 编号、配置设备数、实例配额、文件数、已用字节、淘汰水位、检查间隔、每轮 key 比例和策略。
手动配额达到或超过可用空间的 99% 时，ERROR 日志提示配置值、可用字节数、99% 限制、允许的最大整数 GiB 值和自动模式配置。
读写阶段通过返回码和 trace 观测。实际回收批次使用 DEBUG 日志，字段包括 foreground、
capacity、usedBefore/usedAfter、reservedBytes、rounds、
examinedFiles、deletedFiles、deletedFileBytes 和 ret。

UfsTracerType 统一定义入口与核心操作，在实际耗时操作前后使用 BIO_TRACE_START/END 记录耗时和返回码。
单调用函数在调用前后计时，多调用公共函数在内部核心操作处统一计时。
公共操作的细分计时避开额外参数校验、路径拼接、长度换算和调用方的记账、回调。

| 阶段 | 打点 |
| --- | --- |
| UnderFS 入口 | UFS_TRACE_PUT、UFS_TRACE_GET、UFS_TRACE_DEL、UFS_TRACE_STAT、UFS_TRACE_EXIST、UFS_TRACE_LIST |
| 写入准入 | UFS_TRACE_PUT_RESERVE |
| 文件打开与写入 | UFS_TRACE_PUT_CREAT 统计 LocalFS 目标 `open` 和 SharedFS `mkostemp`，UFS_TRACE_PUT_WRITE 统计整个写入循环，包含 `EINTR` 重试和短写续写 |
| SharedFS 文件发布 | UFS_TRACE_PUT_RENAME 统计 `rename` |
| 索引定位与候选选择 | UFS_TRACE_LOOKUP、UFS_TRACE_EVICT_SELECT |
| key 哈希 | UFS_TRACE_HASH_KEY 仅统计 SHA256 调用 |
| 数据读取 | UFS_TRACE_GET_READ 统计 ReadValue 调用 ReadAvailable 或 ReadWithTail 的耗时及返回码，包含短读补读和回退 |
| 删除与淘汰 | UFS_TRACE_UNLINK 统计 unlink。UFS_TRACE_EVICT_FILE 仅统计 DeleteEvictionCandidate 调用 |
| 恢复 | UFS_TRACE_RECOVER 统计恢复扫描和索引重建的总耗时 |

trace 输出开始次数、成功与失败次数，以及成功调用的平均、最小和最大耗时。
入口打点按 API 返回码统计，非零返回值计入失败次数，包括 BIO_NOT_EXISTS 和 BIO_READ_EXCEED。
函数调用打点按函数完成次数统计，耗时包含函数内部的短写补齐、多次读取和 EINTR 处理。
直接包裹系统调用的打点按每次调用统计。调用失败时先保存 errno，再结束打点并执行错误处理。
接口范围校验失败与系统调用失败分别体现在入口和操作打点中。

| 验证目标 | 可复现入口 |
| --- | --- |
| LRU 提升、引用释放、候选摘除、重插及并发一致性 | `test_file_eviction_policy.cpp` |
| 本地读写、参数校验与生命周期 | `test_local_system.cpp` |
| 实例容量、水位、空间回收和文件删除 | `test_local_system_eviction.cpp` |
| 文件格式、启动恢复、损坏文件隔离和元数据事件 | `test_local_system_recovery.cpp` |
| 共享文件系统的读写及错误处理 | `test_shared_system.cpp` |
| 下刷 DELETE 过滤与恢复关系 | [WCache 单元测试](../../ubsio-boostio/test/llt/unit-tests/cache/write/test_wcache_global_evict.cpp) |

BoostIO 单元测试入口为在 ubsio-boostio/test/llt 中执行 `bash run_dt.sh`。
应用端到端写入性能按 API 返回、全部下刷完成和数据文件同步完成分别计时，验证记录使用明确的完成条件。
