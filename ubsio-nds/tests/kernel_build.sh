#!/usr/bin/env bash
# Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
# ubs-io is licensed under the Mulan PSL v2.

# Run in a disposable Linux build environment with access to the package mirrors.
set -euo pipefail
umask 077

kernel_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/../kernel" && pwd)
scratch=$(mktemp -d /tmp/nds-build-test.XXXXXXXX)
trap 'rm -rf -- "$scratch"' EXIT
cp "$kernel_dir/build.sh" "$kernel_dir/targets.json" "$scratch/"
cd "$scratch"

target=oe-24.03-sp4-159
module="ko/$target/p2p_dev.ko"
crc_module="ko_test/$target/p2p_dev-crc.ko"

# Help and rejected arguments must not start a download.
bash build.sh --help >/dev/null
if bash build.sh --jobs 0 --target_id "$target" >invalid.log 2>&1; then
	echo "invalid job count was accepted" >&2
	exit 1
fi
test ! -e work
test ! -e packages

# Start with just the script and manifest, then rebuild using the same cache.
bash build.sh --target_id "$target"
test -s "$module"
test ! -e "$crc_module"
read -r revision < work/olk-26.09/.git/HEAD
[[ "$revision" =~ ^[0-9a-f]{40}$ ]]
grep -Fq "$revision" targets.json
grep -Fq "$revision" "$kernel_dir/../cmake/config_xds.cmake"
find packages -type f -printf '%p %i %T@\n' | sort > cache.before
test -s cache.before
GIT_ALLOW_PROTOCOL=file bash build.sh --target_id "$target" --test
test -s "$module"
test -s "$crc_module"
if cmp -s "$module" "$crc_module"; then
	echo "the CRC module matches the regular module" >&2
	exit 1
fi
find packages -type f -printf '%p %i %T@\n' | sort > cache.after
diff -u cache.before cache.after
echo "NDS kernel clean build, cache reuse and CRC build passed"
