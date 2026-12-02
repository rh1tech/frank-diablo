#!/bin/bash
# frank-diablo — dev loop: rebuild, reflash over the console (~BOOT~), capture
# the boot log.   tools/dev.sh [SECONDS] [TARGET] [build options...]
#   e.g. tools/dev.sh 20 frank-diablo-diag     tools/dev.sh 30 frank-diablo hid
#
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
cd "$(dirname "$0")/.."
SECS=${1:-20}
TARGET=${2:-frank-diablo}
shift 2 2>/dev/null || shift $#
SUFFIX=""
for a in "$@"; do SUFFIX="$SUFFIX-$a"; done
DIR=build/m2$SUFFIX
TARGET=$TARGET ./build.sh "$@" || { echo "BUILD FAILED"; exit 1; }
./flash.sh "$TARGET" "$DIR" || { echo "FLASH FAILED"; exit 1; }
echo "flashed $DIR/m2_$TARGET.uf2"
DX_WAIT=5 python3 tools/console.py cap "$SECS" build/boot.log
cat build/boot.log
