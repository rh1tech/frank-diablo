#!/bin/bash
# frank-diablo — host test build: host/build.sh [asan]  -> build/host/frank-diablo-host
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
cd "$(dirname "$0")/.."
ASAN=OFF
[ "$1" = asan ] && ASAN=ON
cmake -S host -B build/host -G Ninja -DASAN=$ASAN -DDVL_SOUND=${SOUND:-ON} > build/host.cmake.log 2>&1 || { cat build/host.cmake.log; exit 1; }
ninja -C build/host > build/host.build.log 2>&1 || { grep -E "error|FAILED|Undefined|referenced from" build/host.build.log | cut -c1-250 | head -40; exit 1; }
echo "build/host/frank-diablo-host"
