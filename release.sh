#!/bin/bash
#
# frank-diablo — Diablo (devilutionX) for RP2350
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Release firmware, each board at 504 MHz (HDMI). Heavy game: not playable
# at 252 MHz, so no 252 (or 378) MHz image is ever released:
#   ./release.sh [VERSION]      VERSION "A.BB" (default: version.txt, as it is)
# Output: release/<board>_frank-diablo_<MHz>_A_BB.uf2 for M2 (FRANK M2), NA
# and NB (FRANK Next rev A and B), OL (Olimex RP2350pc), FN (FRANK Nano), FZ
# (FRANK Z0), Z0 (Waveshare RP2350-PiZero) and DV (Pico DV Demo Base with a
# Pico Plus 2; Z0 and DV: PIO HDMI). USB_HID
# builds: USB is the keyboard/mouse host (FN, FZ: on PIO-USB), no console. The
# sound goes to HDMI or the board's I2S DAC (not FN; Z0 and FZ: a PCM5122 HAT
# when one is fitted), as the settings say
# (Esc / F12 > FRANK Options). No game data is included: the player copies
# DIABDAT.MPQ (or spawn.mpq) to /diablo/ on the SD card.
#
set -e
cd "$(dirname "$0")"
if [ -n "$1" ]; then
    MAJOR=${1%%.*}
    MINOR=$((10#${1#*.}))
    echo "$MAJOR $MINOR" > version.txt
fi
read -r MAJOR MINOR < version.txt
VER=$(printf "%d_%02d" "$MAJOR" "$MINOR")
mkdir -p release
for mhz in 504; do
for b in M2 NA NB OL FN FZ Z0 DV; do
    lc=$(echo "$b" | tr A-Z a-z)
    CLEAN=1 CPU=$mhz BOARD=$b TARGET=frank-diablo ./build.sh hid
    cp "build/$lc-hid/${lc}_frank-diablo.uf2" "release/${lc}_frank-diablo_${mhz}_${VER}.uf2"
    echo "release/${lc}_frank-diablo_${mhz}_${VER}.uf2"
done
done
