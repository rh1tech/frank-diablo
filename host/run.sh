#!/bin/bash
# frank-diablo — run the host build with a harness script.
#   host/run.sh SCRIPT [engine options...]
# SPDX-License-Identifier: GPL-3.0-or-later
cd "$(dirname "$0")/.."
mkdir -p build/host
S=$1; shift
DX_SCRIPT=$S exec build/host/frank-diablo-host "$@"
