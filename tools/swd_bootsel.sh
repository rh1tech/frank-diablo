#!/bin/bash
# frank-diablo — last resort for a hung board with no console: over SWD
# (the debug probe), halt it, load tools/swd_bootsel into SRAM and run it.
# It goes to BOOTSEL; nothing is written to flash. Then ./flash.sh works.
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
cd "$(dirname "$0")/.."
[ -f "$PICO_SDK_PATH/pico_sdk_init.cmake" ] || export PICO_SDK_PATH=$HOME/pico/pico-sdk
B=build/swd_bootsel
# -DPICO_SDK_PATH: a path cached in $B by an older configure would win over the env
[ -f $B/swd_bootsel.elf ] || { cmake -S tools/swd_bootsel -B $B -G Ninja -DPICO_SDK_PATH="$PICO_SDK_PATH" >/dev/null \
    && ninja -C $B >/dev/null; } || { echo "swd_bootsel build failed" >&2; exit 1; }
ENTRY=$(arm-none-eabi-readelf -h $B/swd_bootsel.elf | awk '/Entry point/ {print $4}')
# 1 MHz: with HSTX running, faster SWD corrupts writes (frank-quake2)
# core 0 only: in the two-core mode this openocd's resume fails (core 1 not halted)
openocd -f interface/cmsis-dap.cfg -c "adapter speed 1000" -c "set USE_CORE 0" -f target/rp2350.cfg \
    -c init -c "halt" -c "load_image $B/swd_bootsel.elf" -c "reg pc $ENTRY" \
    -c "reg msp 0x20082000" -c "resume" -c exit 2>&1 | grep -iE "error|halted|downloaded" | head -5
for _ in $(seq 1 30); do picotool info >/dev/null 2>&1 && { echo "in BOOTSEL"; exit 0; }; sleep 1; done
echo "not in BOOTSEL"; exit 1
