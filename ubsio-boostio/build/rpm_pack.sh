#!/bin/bash
# ***********************************************************************
# Copyright: (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
# script for Huawei ubs-io to build pkg
# version: 1.0.0
# ***********************************************************************

set -euo pipefail
exec bash "$(dirname -- "$0")/../../packaging/rpm/build.sh" boostio "$@"
