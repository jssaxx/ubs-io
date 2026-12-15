#!/bin/bash
# Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
# SPDX-License-Identifier: MulanPSL-2.0

set -euo pipefail
# The stock SP4 HCOM headers predate the multicast API used by MemStore.
if [[ -n "${UBSIO_HCOM_ROOT:-}" ]]; then
    hcom=$(realpath -e -- "$UBSIO_HCOM_ROOT")
    if [[ ! "$hcom" =~ ^[[:alnum:]_./+-]+$ || ! -f "$hcom/include/hcom/multicast/multicast_def.h" ||
          ! -f "$hcom/lib/libhcom.so" ]]; then
        echo "UBSIO_HCOM_ROOT must point to a multicast-enabled HCOM installation without spaces." >&2
        exit 1
    fi
    export CMAKE_FLAGS="${CMAKE_FLAGS:-} -DHCOM_SYSTEM_INCLUDE_DIR=$hcom/include -DHCOM_SYSTEM_SHARED_LIBRARY=$hcom/lib/libhcom.so "
fi
exec bash "$(dirname -- "$0")/../packaging/rpm/build.sh" memstore "$@"
