#!/bin/bash
# Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
# SPDX-License-Identifier: MulanPSL-2.0

set -euo pipefail

case "${1:-}" in
    boostio) skip=memstore ;;
    memstore) skip=boostio ;;
    *) echo "Usage: bash $0 {boostio|memstore}" >&2; exit 2 ;;
esac
if [[ $# -ne 1 ]]; then
    echo "Unexpected argument: $2" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
spec="$root/packaging/rpm/ubs-io.spec"
version=$(awk '/^Version:/ {print $2; exit}' "$spec")
if [[ ! "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "Invalid version in $spec" >&2
    exit 1
fi
if [[ "$(uname -sm)" != "Linux aarch64" ]]; then
    echo "The ubs-io RPMs require an aarch64 Linux build host." >&2
    exit 1
fi
if [[ ! "$root" =~ ^[[:alnum:]_./+-]+$ ]]; then
    echo "Use a checkout path containing only letters, digits and _./+- for rpmbuild." >&2
    exit 1
fi

if ! command -v rpmbuild >/dev/null; then
    echo "rpmbuild is required (package rpm-build)." >&2
    exit 1
fi

# Keep each run isolated from previous RPMs and the user's ~/rpmbuild.
mkdir -p "$root/dist/rpm"
top=$(mktemp -d "$root/dist/rpm/$1.XXXXXXXX")
echo "RPM build directory: $top"
mkdir -p "$top"/{BUILD,BUILDROOT,RPMS,SOURCES,SPECS,SRPMS}
cp "$spec" "$top/SPECS/"
git -C "$root" archive --format=tar.gz --prefix="ubs-io-$version/" \
    -o "$top/SOURCES/ubs-io-$version.tar.gz" HEAD

rpmbuild -ba --define "_topdir $top" --without "$skip" "$top/SPECS/ubs-io.spec"
echo "Binary RPMs: $top/RPMS/aarch64/"
echo "Source RPM: $top/SRPMS/"
