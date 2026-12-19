#!/bin/bash
# ***********************************************************************
# Copyright: (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.
# script for Huawei ubs-io to build pkg
# version: 1.0.0
# ***********************************************************************

set -e
usage() {
    echo "Usage: $0 [ -h | -help ] [ -t | -type <build_type> ] [--ut=UT] [--cli=Diagnose] [--tp=tracepoint] [--pms=prometheus] [--san=asan] [--build_kv <ON|OFF>] [--build_kv_python <ON|OFF>] [--pkg [pkg_dir]] [--prepare_3rdparty]"
    echo "build_type: [debug, release, clean]"
    echo "Examples:"
    echo " 1 ./build.sh -t release // 禁止添加tp功能, 对外发布包禁止添加cli功能"
    echo " 2 ./build.sh -t debug // 默认添加cli和tp功能"
    echo " 3 ./build.sh -t debug [--ut] // 限制仅DT构建脚本使用"
    echo " 4 ./build.sh -t debug --san=asan // Build BoostIO and test tools with ASan+UBSan"
    echo " 5 ./build.sh -t release --build_kv OFF // Skip UBSIO-KV packaging"
    echo " 6 ./build.sh -t release --build_kv_python ON // Build UBSIO-KV Python binding and wheel"
    echo " 7 ./build.sh -t release --pkg // Copy built libraries to dist/lib"
    echo " 8 ./build.sh -t release --pkg /tmp/boostio-lib // Copy built libraries to specified directory"
    echo " 9 ./build.sh --prepare_3rdparty // Download third-party sources for offline builds"
    echo "Environment: UBSIO_HCOM_ENABLE_RDMA=<ON|OFF> (default: ON; default with --pkg: OFF)"
    echo "Environment: UBSIO_USE_CXX11_ABI=<ON|OFF> (default: OFF for MemCache compatibility)"
    echo
    exit 1;
}

copy_named_libs_from_dir() {
    local src_dir=$1
    local dst_dir=$2
    shift 2
    local lib_name copy_mode

    [[ -d "${src_dir}" ]] || return 0
    for lib_name in "$@"; do
        [[ -e "${src_dir}/${lib_name}" || -L "${src_dir}/${lib_name}" ]] || continue
        copy_mode=-a
        [[ "${lib_name}" == libhcom.so.0 ]] && copy_mode=-L
        \cp "${copy_mode}" -T --remove-destination "${src_dir}/${lib_name}" "${dst_dir}/${lib_name}" || return 1
        if [[ "${BUILD_TYPE}" == "release" && "${SANITIZER_FLAG}" != "ON" &&
              "${lib_name}" == *.so* && ! -L "${dst_dir}/${lib_name}" ]]; then
            strip --strip-debug "${dst_dir}/${lib_name}" || return 1
        fi
    done
}

copy_liburing_to_dir() {
    local dst_dir=$1
    local src_dir="${PROJ_DIR}/dist/3rdparty/liburing/lib"
    local lib_path lib_name

    [[ -d "${src_dir}" ]] || return 0
    # 系统安装的 liburing 版本可能不是 2.6，复制全部条目以保留版本文件和 ABI 链接。
    for lib_path in "${src_dir}"/liburing.so*; do
        [[ -e "${lib_path}" || -L "${lib_path}" ]] || continue
        lib_name="$(basename "${lib_path}")"
        copy_named_libs_from_dir "${src_dir}" "${dst_dir}" "${lib_name}" || return 1
    done
}

require_staged_lib() {
    local lib_path=$1

    if [[ ! -e "${lib_path}" ]]; then
        echo "Missing staged third-party library ${lib_path}." >&2
        echo "Rebuild with build.sh so the dependency is built or copied from the system." >&2
        return 1
    fi
}

bundle_thirdparty_libs() {
    local dst_lib_dir=$1

    require_staged_lib "${PROJ_DIR}/dist/3rdparty/libboundscheck/lib/libboundscheck.so" || return 1
    require_staged_lib "${PROJ_DIR}/dist/3rdparty/liburing/lib/liburing.so" || return 1
    copy_named_libs_from_dir "${PROJ_DIR}/dist/3rdparty/libboundscheck/lib" \
        "${dst_lib_dir}" libboundscheck.so || return 1
    copy_liburing_to_dir "${dst_lib_dir}" || return 1
}

validate_pkg_lib_dir() {
    local pkg_lib_dir="$1"

    if [[ ! -d "${pkg_lib_dir}" ]]; then
        echo "Invalid pkg dir ${pkg_lib_dir}: directory does not exist."
        exit 1
    fi
}

package_libs() {
    local pkg_lib_dir="$1"
    local default_pkg_lib_dir="${PROJ_DIR}/dist/lib"
    local boostio_lib_dir="${PROJ_DIR}/dist/boostio/lib"
    local hcom_source="${boostio_lib_dir}/libhcom.so.0"
    local -a src_dirs=("${boostio_lib_dir}" "${PROJ_DIR}/dist/3rdparty/liburing/lib"
                       "${PROJ_DIR}/dist/3rdparty/libboundscheck/lib")
    [[ "$BUILD_KV" == "ON" ]] && src_dirs+=("${PROJ_DIR}/../ubsio-kv/dist/lib")
    [[ "$CLI_FLAG" == "ON" ]] && src_dirs+=("${PROJ_DIR}/dist/test_tools/lib")
    local src_dir
    for src_dir in "${src_dirs[@]}"; do
        if [[ "${pkg_lib_dir}" -ef "${src_dir}" ]]; then
            echo "Invalid pkg dir ${pkg_lib_dir}: ${src_dir} is a package source directory." >&2
            return 1
        fi
    done
    if [[ ! -f "${hcom_source}" ]] ||
        ! LC_ALL=C readelf -hWd -- "${hcom_source}" | awk '
            NR == 1 && $0 == "ELF Header:" { elf = 1 }
            $1 == "Type:" && $2 == "DYN" { shared = 1 }
            $2 == "(SONAME)" && $NF == "[libhcom.so.0]" { soname = 1 }
            END { exit !(elf && shared && soname) }'; then
        echo "Expected an HCOM shared library with SONAME libhcom.so.0 at ${hcom_source}" >&2
        return 1
    fi
    require_staged_lib "${PROJ_DIR}/dist/3rdparty/libboundscheck/lib/libboundscheck.so" || return 1
    require_staged_lib "${PROJ_DIR}/dist/3rdparty/liburing/lib/liburing.so" || return 1

    echo "Packaging libraries to ${pkg_lib_dir}"
    if [[ "${pkg_lib_dir}" == "${default_pkg_lib_dir}" ]]; then
        rm -rf "${pkg_lib_dir}"
    fi
    mkdir -p "${pkg_lib_dir}"

    copy_named_libs_from_dir "${boostio_lib_dir}" "${pkg_lib_dir}" \
        libbio_common.so \
        libbio_interceptor_server.so \
        libbio_sdk.a \
        libbio_sdk.so \
        libbio_sdk.so.1 \
        libbio_sdk.so.1.0.0 \
        libbio_security.so \
        libbio_server.so \
        libbio_tracepoint.so \
        libbio_underfs.so \
        libhcom.so.0 \
        libhtracer.so \
        libock_interceptor.so \
        libock_iofwd_proxy.so \
        libtracepoint.so || return 1

    local stale_lib
    for stale_lib in "${pkg_lib_dir}"/libhcom.so*; do
        if [[ "${stale_lib}" != "${pkg_lib_dir}/libhcom.so.0" ]]; then
            rm -f -- "${stale_lib}" || return 1
        fi
    done

    bundle_thirdparty_libs "${pkg_lib_dir}" || return 1

    if [[ "$BUILD_KV" == "ON" ]]; then
        copy_named_libs_from_dir "${PROJ_DIR}/../ubsio-kv/dist/lib" "${pkg_lib_dir}" \
            libubsio_kvc.so \
            libubsio_kvc.so.1 \
            libubsio_kvc.so.1.0.0
    fi

    if [[ "$CLI_FLAG" == "ON" ]]; then
        copy_named_libs_from_dir "${PROJ_DIR}/dist/test_tools/lib" "${pkg_lib_dir}" \
            libcli_agent.so \
            libsdk_diagnose.so \
            libserver_diagnose.so
    fi
}

CURRENT_PATH="$(dirname "${BASH_SOURCE[0]}")"
PROJ_DIR="$(realpath "${CURRENT_PATH}")"
BUILD_DIR=${PROJ_DIR}/Build
BUILD_UT=OFF
TP_FLAG=OFF
CLI_FLAG=OFF
PROMETHEUS_FLAG=OFF
SANITIZER_FLAG=OFF
BUILD_KV=ON
BUILD_KV_PYTHON=OFF
BUILD_PKG=OFF
PKG_LIB_DIR=""
CUSTOM_PKG_LIB_DIR=OFF
UBSIO_ENABLE_ORIGIN_RUNPATH=OFF
PREPARE_3RDPARTY=OFF
BUILD_TYPE=debug
UBSIO_USE_CXX11_ABI=${UBSIO_USE_CXX11_ABI-OFF}
case "${UBSIO_USE_CXX11_ABI^^}" in
    OFF) BOOSTIO_CXX_ABI=0 ;;
    ON)  BOOSTIO_CXX_ABI=1 ;;
    *) echo "Invalid UBSIO_USE_CXX11_ABI value: ${UBSIO_USE_CXX11_ABI}" >&2; usage ;;
esac
if [[ "${UBSIO_HCOM_ENABLE_RDMA+x}" == "x" ]]; then
    UBSIO_HCOM_ENABLE_RDMA=${UBSIO_HCOM_ENABLE_RDMA^^}
    [[ "$UBSIO_HCOM_ENABLE_RDMA" != "ON" && "$UBSIO_HCOM_ENABLE_RDMA" != "OFF" ]] && \
        echo "Invalid UBSIO_HCOM_ENABLE_RDMA value: $UBSIO_HCOM_ENABLE_RDMA" && usage
    UBSIO_HCOM_ENABLE_RDMA_USER_SET=ON
else
    UBSIO_HCOM_ENABLE_RDMA=ON
    UBSIO_HCOM_ENABLE_RDMA_USER_SET=OFF
fi
arch=$(uname -m)
if [ ! -d "${BUILD_DIR}" ]; then
    mkdir -p ${BUILD_DIR}
fi

while true; do
    case "$1" in
        -t | --type )
            type=$2
            type=${type,,}
            [[ "$type" != "debug" && "$type" != "release" && "$type" != "clean" ]] && echo "Invalid build type $2" && usage
            if [[ "$type" == 'debug' ]]; then
                BUILD_TYPE=debug
                TP_FLAG=ON
                CLI_FLAG=ON
            elif [[ "$type" == 'release' ]]; then
                BUILD_TYPE=release
            elif [[ "$type" == 'clean' ]]; then
                BUILD_TYPE=clean
            fi
            shift 2
            ;;
		    --ut )
            BUILD_UT=ON
            TP_FLAG=ON
            CLI_FLAG=ON
            shift ;;
        --cli )
            CLI_FLAG=ON
            shift ;;
        --tp )
            TP_FLAG=ON
            shift ;;
        --pms )
            PROMETHEUS_FLAG=ON
            shift ;;
        --build_kv )
            kv_flag="$2"
            kv_flag=${kv_flag^^}
            [[ "$kv_flag" != "ON" && "$kv_flag" != "OFF" ]] && echo "Invalid build_kv flag $2" && usage
            BUILD_KV=$kv_flag
            shift 2 ;;
        --build_kv_python )
            kv_python_flag="$2"
            kv_python_flag=${kv_python_flag^^}
            [[ "$kv_python_flag" != "ON" && "$kv_python_flag" != "OFF" ]] && echo "Invalid build_kv_python flag $2" && usage
            BUILD_KV_PYTHON=$kv_python_flag
            shift 2 ;;
        --pkg )
            BUILD_PKG=ON
            if [[ -n "${2:-}" && "$2" != -* ]]; then
                PKG_LIB_DIR="$(realpath -m "$2")"
                CUSTOM_PKG_LIB_DIR=ON
                shift 2
            else
                shift
            fi
            ;;
        --pkg=* )
            BUILD_PKG=ON
            pkg_dir="${1#--pkg=}"
            [[ -z "${pkg_dir}" ]] && echo "Invalid pkg dir $1" && usage
            PKG_LIB_DIR="$(realpath -m "${pkg_dir}")"
            CUSTOM_PKG_LIB_DIR=ON
            shift
            ;;
        --prepare_3rdparty )
            PREPARE_3RDPARTY=ON
            shift
            ;;
        --san=asan | --san=asan-ubsan | --asan | --asan-ubsan )
            SANITIZER_FLAG=ON
            shift ;;
        --san )
            [[ "$2" != "asan" && "$2" != "asan-ubsan" ]] && echo "Invalid sanitizer $2" && usage
            SANITIZER_FLAG=ON
            shift 2 ;;
		    -h | -help )
            usage
            exit 0
            ;;
        * )
            break;;
    esac
done

if [[ "$BUILD_PKG" == "ON" ]]; then
    UBSIO_ENABLE_ORIGIN_RUNPATH=ON
    if [[ "$UBSIO_HCOM_ENABLE_RDMA_USER_SET" == "OFF" ]]; then
        UBSIO_HCOM_ENABLE_RDMA=OFF
    fi
fi

if [[ "$PREPARE_3RDPARTY" == "ON" ]]; then
    bash "${PROJ_DIR}/3rdparty/prepare_sources.sh"
    exit 0
fi

if [[ "$CUSTOM_PKG_LIB_DIR" == "ON" ]]; then
    validate_pkg_lib_dir "${PKG_LIB_DIR}"
fi

if [[ "$BUILD_TYPE" == "clean" ]]; then
    cd $BUILD_DIR
    BUILD_CMD="make clean"
    echo
    echo $BUILD_CMD
    $BUILD_CMD || {
        echo "Failed to clean boostio."
        exit 1
    }

    echo
    echo "clean boostio successful."
    rm -rf ${PROJ_DIR}/dist
    exit 0
fi

if [[ "$BUILD_TYPE" == "release" ]]; then
    TP_FLAG=OFF
    CMAKE_FLAGS+='-DOPEN_RELEASE=ON '
else
    CMAKE_FLAGS+='-DOPEN_RELEASE=OFF '
fi

if [[ "$TP_FLAG $arch" == 'ON aarch64' ]]; then
    CMAKE_FLAGS+='-DOPEN_TP=ON '
else
    CMAKE_FLAGS+='-DOPEN_TP=OFF '
fi

if [[ "$CLI_FLAG" == 'ON' ]]; then
    CMAKE_FLAGS+="-DOPEN_CLI=ON "
else
    CMAKE_FLAGS+="-DOPEN_CLI=OFF "
fi

if [[ "$BUILD_UT" == 'ON' ]]; then
    TEST_TOOL_PATH=${TEST_TOOL_PATH:-"${PROJ_DIR}/dist/boostio_test_tools/abi${BOOSTIO_CXX_ABI}"}
    if [[ ! -d "${TEST_TOOL_PATH}/googletest" ]]; then
        echo "boostio test tools are not installed, installing..."
        BOOSTIO_TEST_TOOL_PATH="${TEST_TOOL_PATH}" BOOSTIO_CXX_ABI="${BOOSTIO_CXX_ABI}" \
            bash "${PROJ_DIR}/build/install_test_tools.sh"
    fi

    CMAKE_FLAGS+="-DDEBUG_UT=ON "
    CMAKE_FLAGS+="-DTEST_TOOL_INSTALL_PATH=${TEST_TOOL_PATH} "
else
    CMAKE_FLAGS+="-DDEBUG_UT=OFF "
fi

if [[ "$PROMETHEUS_FLAG" == 'ON' ]]; then
    CMAKE_FLAGS+="-DOPEN_PROMETHEUS=ON "
else
    CMAKE_FLAGS+="-DOPEN_PROMETHEUS=OFF "
fi

if [[ "$SANITIZER_FLAG" == 'ON' ]]; then
    CMAKE_FLAGS+="-DBOOSTIO_ENABLE_ASAN_UBSAN=ON "
else
    CMAKE_FLAGS+="-DBOOSTIO_ENABLE_ASAN_UBSAN=OFF "
fi
CMAKE_FLAGS+="-DUBSIO_ENABLE_ORIGIN_RUNPATH=${UBSIO_ENABLE_ORIGIN_RUNPATH} "
CMAKE_FLAGS+="-DUBSIO_HCOM_ENABLE_RDMA=${UBSIO_HCOM_ENABLE_RDMA} "
CMAKE_FLAGS+="-DUBSIO_USE_CXX11_ABI=${UBSIO_USE_CXX11_ABI^^} "

CPU_PROCESSOR_NUM=$(($(grep processor /proc/cpuinfo | wc -l) -2)) # CI环境核数会波动, 个人使用时用这个变量
CMAKE_CMD="cmake -DCMAKE_BUILD_TYPE=$BUILD_TYPE $CMAKE_FLAGS $PROJ_DIR"
BUILD_CMD="make install -j 16" # CI环境核数会波动, 默认只用16
cd $BUILD_DIR
echo $CMAKE_CMD
$CMAKE_CMD || {
    echo "Failed to configure boostio build."
	  exit 1
}
echo $BUILD_CMD
$BUILD_CMD || {
	  echo "Failed to build boostio."
	  exit 1
}
cd ${PROJ_DIR}/dist
if [[ "$PROMETHEUS_FLAG" == 'ON' ]];then
	  \cp 3rdparty/prometheus/lib64/*.so* bio/lib/.
fi


if [[ "$CLI_FLAG" == "ON" && "$BUILD_UT" != "ON" ]]; then
    cd ${PROJ_DIR}/../ubsio-common/cli
    CLI_BUILD_FLAGS=""
    if [[ "$SANITIZER_FLAG" == "ON" ]]; then
        CLI_BUILD_FLAGS+="--san=asan"
    fi
    bash build.sh ${CLI_BUILD_FLAGS} --origin_runpath ${UBSIO_ENABLE_ORIGIN_RUNPATH}
    cd ${PROJ_DIR}/dist
    mkdir -p test_tools
    mkdir -p test_tools/bin
    mkdir -p test_tools/lib
    mkdir -p test_tools/conf
    mv bio/bin/bio_console test_tools/bin/.
    mv bio/lib/libsdk_diagnose.so test_tools/lib/.
    mv bio/lib/libserver_diagnose.so test_tools/lib/.
    mv ${PROJ_DIR}/../ubsio-common/cli/Build/src/libcli_agent.so test_tools/lib/.
    mv ${PROJ_DIR}/../ubsio-common/cli/Build/src/cli_server test_tools/bin/.
    mv ${PROJ_DIR}/../ubsio-common/cli/Build/src/cli_client test_tools/bin/.
    \cp ../configs/ubsio_sdk_test.conf test_tools/conf/.
    tar -czvf BoostIO_$(uname -s)-$(arch)_test_tools.tar.gz test_tools
fi

rm -rf boostio
mv bio boostio
# 三方运行库同样随 tar 软件包交付；rpm 依赖系统包（见 ubs-io.spec 的 Requires），
# 打包 rpm 时会排除这些文件以避免与系统包冲突。
bundle_thirdparty_libs "${PROJ_DIR}/dist/boostio/lib" || exit 1
if [[ "$BUILD_KV" == "ON" ]]; then
    mkdir -p ${PROJ_DIR}/dist/boostio/kv
    mkdir -p ${PROJ_DIR}/dist/boostio/kv/lib
    mkdir -p ${PROJ_DIR}/dist/boostio/kv/include
    if [[ "$BUILD_KV_PYTHON" == "ON" ]]; then
        mkdir -p ${PROJ_DIR}/dist/boostio/kv/pkg
    fi
    cd ${PROJ_DIR}/../ubsio-kv/
    bash build.sh -t ${BUILD_TYPE} --build_python ${BUILD_KV_PYTHON} \
        --origin_runpath ${UBSIO_ENABLE_ORIGIN_RUNPATH}
    cd ${PROJ_DIR}/dist
    \cp ${PROJ_DIR}/../ubsio-kv/dist/lib/* ${PROJ_DIR}/dist/boostio/kv/lib/.
    \cp ${PROJ_DIR}/../ubsio-kv/dist/include/* ${PROJ_DIR}/dist/boostio/kv/include/.
    if [[ "$BUILD_KV_PYTHON" == "ON" ]]; then
        \cp ${PROJ_DIR}/../ubsio-kv/dist/pkg/* ${PROJ_DIR}/dist/boostio/kv/pkg/.
    fi
fi

if [[ "$BUILD_PKG" == "ON" ]]; then
    [[ -z "${PKG_LIB_DIR}" ]] && PKG_LIB_DIR="${PROJ_DIR}/dist/lib"
    package_libs "${PKG_LIB_DIR}"
fi

tar -czvf BoostIO_1.0.0_$(uname -s)-$(arch)_${BUILD_TYPE}.tar.gz boostio
