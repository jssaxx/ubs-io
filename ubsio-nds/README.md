# UBSIO NDS facade

`ubsio-nds` 提供 NDS 内核模块和用户态库。应用通过 `ndsFile*` C 接口使用 NDS。

接口定义见 [`include/ascend_nds.h`](include/ascend_nds.h)，使用说明见 [Ascend NDS API](../docs/ubsio-nds/ascend_nds_api.md)，底层原语见 [NDS API 原语](../docs/ubsio-nds/nds_api.md)。

## 安装依赖

请按使用场景准备 Linux 环境。构建内核模块时需联网。

| 使用场景 | 依赖 | 版本或安装要求 |
| --- | --- | --- |
| 构建内核模块 | Bash、可用的软件源 | APT 环境支持普通用户构建。DNF/YUM 环境缺少基础工具时，自动安装需要 root 权限 |
| 构建用户态库 | Bash、Git、GNU Make、GCC、CMake、C++ 编译器 | Git 支持稀疏检出，CMake ≥ 3.16，C++ 编译器支持 C++17 |
| 加载内核模块 | `kmod`、Ascend 驱动、NVMe 驱动 | 在目标宿主机上安装并加载驱动 |

## 构建

以下命令均从仓库根目录执行。

### 内核模块

内核模块支持在 ARM64 上原生编译，也支持在 x86_64 Linux 编译机或非特权容器中交叉编译。根据目标宿主机的操作系统、架构和 `uname -r` 选择下表中的目标 ID。省略 `--target_id` 时构建 [targets.json](kernel/targets.json) 中的全部目标。

**构建**

```bash
# 单个目标
bash ubsio-nds/kernel/build.sh --target_id oe-24.03-sp4-159

# 多个目标
bash ubsio-nds/kernel/build.sh --target_id kylin-v10-sp2-25.45 --target_id ubuntu-22.04-5.15.0-25

# 全部目标
bash ubsio-nds/kernel/build.sh
```

可用 `--jobs 8` 指定并行数，或用 `--test` 额外构建 CRC 测试模块。

**安装**

将 `ubsio-nds/kernel/ko/<目标 ID>/p2p_dev.ko` 复制到目标宿主机，在模块所在目录执行以下命令。容器部署时，将宿主机的 `/dev/p2p_device` 映射到容器内的同名路径。

```bash
sudo insmod ./p2p_dev.ko
```

**检查**

```bash
lsmod | grep '^p2p_dev '
ls -l /dev/p2p_device
```

如果 `lsmod` 列出 `p2p_dev`，且 `ls -l` 显示 `/dev/p2p_device` 为字符设备（首列以 `c` 开头），则模块已成功加载。

### 用户态库

```bash
bash ubsio-nds/build.sh -t release
```

### 构建产物

用户态库也可通过 `bash scripts/build.sh --components nds` 构建。

| 产物 | 组件构建路径 | 统一入口汇总路径 |
| --- | --- | --- |
| 内核模块 | `ubsio-nds/kernel/ko/<目标 ID>/p2p_dev.ko` | — |
| CRC 测试模块（`--test`） | `ubsio-nds/kernel/ko_test/<目标 ID>/p2p_dev-crc.ko` | — |
| 用户态库 | `ubsio-nds/dist/lib/libascend_nds.so` | `output/lib/libascend_nds.so` |
| C 接口头文件 | `ubsio-nds/dist/include/ascend_nds.h` | — |
| 读性能测试程序（可选） | `ubsio-nds/dist/bin/test_nds` | `output/bin/test_nds`（加 `--nds-bench ON`） |

## 支持的操作系统及内核版本

| 操作系统 | 内核版本（`uname -r`） | 目标 ID（`--target_id`） |
| --- | --- | --- |
| openEuler 24.03 LTS SP4 | `6.6.0-159.4.3.154.oe2403sp4.aarch64` | `oe-24.03-sp4-159` |
| openEuler 24.03 LTS SP1 | `6.6.0-72.0.0.76.oe2403sp1.aarch64` | `oe-24.03-sp1-72` |
| openEuler 22.03 LTS SP4 | `5.10.0-302.0.0.205.oe2203sp4.aarch64` | `oe-22.03-sp4-302` |
| openEuler 22.03 LTS SP4 | `5.10.0-216.0.0.115.oe2203sp4.aarch64` | `oe-22.03-sp4-216` |
| openEuler 22.03 LTS SP4 64K | `5.10.0-244.0.0.147.oe2203sp464kb.aarch64` | `oe-22.03-sp4-64k-244` |
| openEuler 22.03 LTS SP1 | `5.10.0-136.12.0.86.oe2203sp1.aarch64` | `oe-22.03-sp1-136` |
| openEuler 22.03 LTS | `5.10.0-60.18.0.50.oe2203.aarch64` | `oe-22.03-lts-60` |
| Kylin V11 | `6.6.0-32.12.v2505.ky11.aarch64` | `kylin-v11-32.12` |
| Kylin V11 | `6.6.0-32.7.v2505.ky11.aarch64` | `kylin-v11-32.7` |
| Kylin V10 SP3 2403 | `4.19.90-89.11.v2401.ky10.aarch64` | `kylin-v10-sp3-2403` |
| Kylin V10 SP3 | `4.19.90-52.22.v2207.ky10.aarch64` | `kylin-v10-sp3-52.22` |
| Kylin V10 SP2 | `4.19.90-25.45.v2101.ky10.aarch64` | `kylin-v10-sp2-25.45` |
| Kylin V10 SP2 | `4.19.90-24.4.v2101.ky10.aarch64` | `kylin-v10-sp2-24.4` |
| Kylin V10 GFB | `4.19.90-25.10.v2101.ky10.aarch64` | `kylin-v10-gfb-25.10` |
| Ubuntu 22.04 | `5.15.0-118-generic` | `ubuntu-22.04-5.15.0-118` |
| Ubuntu 22.04 | `5.15.0-25-generic` | `ubuntu-22.04-5.15.0-25` |

## 使用示例

### 运行读性能测试

运行[读性能测试](benchmarks/test_nds.cpp)前，将 `ASCEND_TOOLKIT_HOME` 设为 Ascend ACL 工具包安装目录，并准备至少 1 MiB 的测试文件。文件所在存储拓扑须可由 NDS 注册，I/O 偏移、长度和缓冲区地址均按 512 字节对齐。

```bash
bash ubsio-nds/build.sh -t release --bench ON
export LD_LIBRARY_PATH="$PWD/ubsio-nds/dist/lib:$ASCEND_TOOLKIT_HOME/lib64:${LD_LIBRARY_PATH:-}"
ubsio-nds/dist/bin/test_nds /path/to/nds-supported-test-file 1024 64 1 0 1
```

参数依次为测试文件、读取长度（KiB）、单次读取粒度（KiB）、线程数、NPU 编号、重复次数。该命令执行 NDS 异步/同步读取及普通 `pread` 对照，结果写入当前目录的 `statistic_out.csv`；若日志出现读取或 NDS 错误，本次结果无效。

### 在宿主机上卸载内核模块

确认所有使用 `/dev/p2p_device` 的进程均已退出后，在宿主机上卸载模块。

```bash
sudo rmmod p2p_dev
```
