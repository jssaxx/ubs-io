#!/bin/bash
# Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
# SPDX-License-Identifier: MulanPSL-2.0

set -euo pipefail

if [[ $# -ne 3 ]]; then
    echo "Usage: bash $0 REFERENCE_DIR BOOSTIO_RPM_DIR MEMSTORE_RPM_DIR" >&2
    exit 2
fi
export LC_ALL=C
shopt -s nullglob
reference=("$1"/ubs-io-*.aarch64.rpm)
boostio=("$2"/*.rpm)
memstore=("$3"/*.rpm)
if (( ${#reference[@]} != 6 || ${#boostio[@]} != 4 || ${#memstore[@]} != 2 )); then
    echo "Expected 6 reference, 4 BoostIO and 2 MemStore binary RPMs." >&2
    exit 1
fi

# Compare package boundaries, dependency flags, scriptlets and installed file metadata.
format='%{NAME}-%{VERSION}-%{RELEASE}.%{ARCH} %{LICENSE}\n'
format+='[requires %{REQUIRENAME} %{REQUIREFLAGS} %{REQUIREVERSION}\n]'
format+='[recommends %{RECOMMENDNAME} %{RECOMMENDFLAGS} %{RECOMMENDVERSION}\n]'
format+='[provides %{PROVIDENAME} %{PROVIDEFLAGS} %{PROVIDEVERSION}\n]'
format+='[file %{FILENAMES} %{FILEMODES:perms} %{FILEUSERNAME} %{FILEGROUPNAME} %{FILEFLAGS} %{FILELINKTOS}\n]'
manifest() {
    rpm -qp --qf "$format" "$1" | sort || return 1
    rpm -qp --scripts "$1"
}

status=0
for ref in "${reference[@]}"; do
    name=${ref##*/}
    case "$name" in
        ubs-io-memstore-*) actual="$3/$name" ;;
        *) actual="$2/$name" ;;
    esac
    if [[ ! -f "$actual" ]]; then
        echo "Missing $actual" >&2
        status=1
        continue
    fi
    echo "Checking $name"
    expected=$(manifest "$ref")
    observed=$(manifest "$actual")
    diff -u --label reference --label built <(echo "$expected") <(echo "$observed") || status=1

    # Header and config contents follow the source revision. Report changes separately.
    query='[%{FILENAMES} %{FILEDIGESTS}\n]'
    before=$(rpm -qp --qf "$query" "$ref" | awk '/\.(h|conf) /')
    after=$(rpm -qp --qf "$query" "$actual" | awk '/\.(h|conf) /')
    if [[ "$before" != "$after" ]]; then
        echo "Header/config digest differences for $name" >&2
        diff -u <(echo "$before") <(echo "$after") || true
    fi
done
exit "$status"
