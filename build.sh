#!/bin/bash
#
# frank-diablo — Diablo (devilutionX) for RP2350
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Usage: [BOARD=M2|NA|NB|OL|TW|FN] ./build.sh [hid]
#   default: USB CDC console on the native USB (dev/debug)
#   hid:     USB is the keyboard/mouse host (no console; FN: on PIO-USB)
# The sound output (HDMI or the I2S DAC) is a setting (Esc / F12 > Options).
# Clocks: frank-sdk's board file (CPU 504 MHz; the M2's PSRAM 168, flash 126; CPU=
# takes another). FRANK_SDK=<dir> builds against another frank-sdk checkout than ./frank-sdk.
# Build dir: build/<board>[-hid] (build/m2, build/ol-hid...). Incremental; CLEAN=1 starts over.

set -e
cd "$(dirname "$0")"

HID=OFF
SUFFIX=""
for a in "$@"; do
    case "$a" in
        hid) HID=ON; SUFFIX="$SUFFIX-hid" ;;
        *) echo "unknown option $a"; exit 1 ;;
    esac
done
CPU=${CPU:-504}
BOARD=$(echo "${BOARD:-M2}" | tr a-z A-Z)
LC=$(echo "$BOARD" | tr A-Z a-z)

if [ -z "$PICO_SDK_PATH" ] || [ ! -f "$PICO_SDK_PATH/pico_sdk_init.cmake" ]; then
    export PICO_SDK_PATH="$HOME/pico/pico-sdk"
fi

DIR=build/$LC$SUFFIX
[ -n "$CLEAN" ] && rm -rf "$DIR"
echo "Building frank-diablo: $BOARD USB_HID=$HID CPU=${CPU}MHz -> $DIR"
cmake -S . -B "$DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DFRANK_BOARD=$BOARD -DUSB_HID=$HID -DDVL_SOUND=${SOUND:-ON} \
    -DCPU_SPEED=$CPU ${FRANK_SDK:+-DFRANK_SDK_PATH=$FRANK_SDK} > "$DIR.cmake.log" 2>&1 \
    || { mkdir -p "$DIR"; cat "$DIR.cmake.log"; exit 1; }
rc=0
ninja -C "$DIR" ${TARGET:-} > "$DIR.build.log" 2>&1 || rc=$?
grep -E "error|warning: .*(implicit|overflow)|FLASH:|RAM:|PSRAM:|FAILED|undefined" "$DIR.build.log" | cut -c1-300 | head -40 || true
exit $rc
