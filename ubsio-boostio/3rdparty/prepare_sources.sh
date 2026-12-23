#!/bin/bash
# Copyright: (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJ_DIR="$(realpath "${SCRIPT_DIR}/..")"
UBS_COMM_DIR="${PROJ_DIR}/3rdparty/ubs-comm/ubs-comm"
UBS_COMM_OFFLINE_DIR="${UBS_COMM_DIR}/3rdparty/offline"
THIRD_PARTY_PACKAGE="${PROJ_DIR}/dist/BoostIO_3rdparty_sources.tar.gz"
GREEN=$'\033[1;32m'
RESET=$'\033[0m'

fetch_repo() {
    local name=$1
    local repo=$2
    local ref=$3
    local dst=$4

    echo "Preparing ${name} at ${dst}"
    if [[ -d "${dst}/.git" ]]; then
        if [[ "$repo" == https://gitcode.com/openeuler/* &&
              "$(git -C "$dst" remote get-url origin)" == https://*/openeuler/"${repo##*/}" ]]; then
            git -C "$dst" remote set-url origin "$repo"
        fi
        git -C "${dst}" fetch --tags origin
        git -C "${dst}" reset --hard HEAD
        git -C "${dst}" clean -fd
    elif [[ -e "${dst}" ]]; then
        if [[ -n "$(find "${dst}" -mindepth 1 -maxdepth 1 -print -quit)" ]]; then
            echo "Non-git directory already exists: ${dst}" >&2
            echo "Move it aside or convert it to the expected git checkout before retrying." >&2
            exit 1
        fi
        git clone "${repo}" "${dst}"
    else
        mkdir -p "$(dirname "${dst}")"
        git clone "${repo}" "${dst}"
    fi

    if git -C "${dst}" rev-parse --verify --quiet "refs/remotes/origin/${ref}" >/dev/null; then
        git -C "${dst}" checkout -B "${ref}" "origin/${ref}"
    else
        git -C "${dst}" checkout --detach "${ref}"
    fi
    git -C "${dst}" reset --hard HEAD
    git -C "${dst}" clean -fd
    git -C "${dst}" submodule update --init --recursive
}

apply_patch_once() {
    local name=$1
    local patch_file=$2
    local dst=$3

    echo "Applying ${name} patch at ${dst}"
    # Upstream CMake files may use CRLF while the patch uses LF.
    if git -C "${dst}" apply --ignore-space-change --unidiff-zero -p1 --reverse --check "${patch_file}" 2>/dev/null; then
        echo "  ${name} patch already applied."
    elif git -C "${dst}" apply --ignore-space-change --unidiff-zero -p1 --check "${patch_file}"; then
        git -C "${dst}" apply --ignore-space-change --unidiff-zero -p1 "${patch_file}"
    else
        echo "Failed to apply ${name} patch: ${patch_file}" >&2
        exit 1
    fi
}

package_3rdparty_sources() {
    echo "Packaging third-party sources to ${THIRD_PARTY_PACKAGE}"
    mkdir -p "$(dirname "${THIRD_PARTY_PACKAGE}")"
    tar --exclude-vcs \
        --exclude='*/build' --exclude='*/build/*' \
        --exclude='*/dist' --exclude='*/dist/*' \
        --exclude='*/obj' --exclude='*/obj/*' \
        --exclude='*.o' --exclude='*.a' --exclude='*.so' --exclude='*.so.*' \
        -czf "${THIRD_PARTY_PACKAGE}" \
        -C "${PROJ_DIR}" \
        3rdparty/libboundscheck/libboundscheck \
        3rdparty/liburing/liburing \
        3rdparty/spdlog/spdlog \
        3rdparty/ubs-comm/ubs-comm
}

fetch_repo "libboundscheck" "https://gitcode.com/openeuler/libboundscheck.git" \
    "v1.1.16" "${PROJ_DIR}/3rdparty/libboundscheck/libboundscheck"
fetch_repo "liburing" "https://gitcode.com/gh_mirrors/li/liburing.git" \
    "liburing-2.6" "${PROJ_DIR}/3rdparty/liburing/liburing"
fetch_repo "spdlog" "https://gitcode.com/GitHub_Trending/sp/spdlog.git" \
    "v1.15.3" "${PROJ_DIR}/3rdparty/spdlog/spdlog"
# Current inference deployment does not enable prometheus. Keep this disabled
# to avoid fetching an unused dependency during offline source preparation.
# fetch_repo "prometheus-cpp" "https://gitcode.com/gh_mirrors/pr/prometheus-cpp.git" \
#     "v1.2.4" "${PROJ_DIR}/3rdparty/prometheus/prometheus"
if [[ -f "${UBS_COMM_DIR}/CMakeLists.txt" ]]; then
    echo "Reusing existing ubs-comm sources at ${UBS_COMM_DIR}"
else
    fetch_repo "ubs-comm" "https://gitcode.com/openeuler/ubs-comm.git" \
        "master" "${UBS_COMM_DIR}"
fi

fetch_repo "ubs-comm libboundscheck" "https://gitcode.com/openeuler/libboundscheck.git" \
    "v1.1.16" "${UBS_COMM_OFFLINE_DIR}/libboundscheck"
fetch_repo "ubs-comm umdk" "https://gitcode.com/openeuler/umdk.git" \
    "br_openEuler_24.03_LTS_SP3" "${UBS_COMM_OFFLINE_DIR}/umdk"
# Normalize upstream CMake URLs before checking either direction of the offline patch.
sed -i -E 's#(GIT_REPOSITORY[[:space:]]+)https://[^/]+/openeuler/(umdk|libboundscheck)\.git#\1https://gitcode.com/openeuler/\2.git#g' \
    "${UBS_COMM_DIR}"/src/hcom/3rdparty/{securec,urma}/CMakeLists.txt \
    "${UBS_COMM_DIR}/src/ubsocket/3rdparty/boundscheck/CMakeLists.txt"
apply_patch_once "ubs-comm offline internal dependencies" \
    "${SCRIPT_DIR}/patches/ubs-comm-offline-internal-deps.patch" "${UBS_COMM_DIR}"

echo "All third-party sources are ready under ${PROJ_DIR}/3rdparty."
package_3rdparty_sources
printf '%sThird-party source package is ready: %s%s\n' "${GREEN}" "${THIRD_PARTY_PACKAGE}" "${RESET}"
