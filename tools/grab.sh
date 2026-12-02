#!/bin/bash
# frank-diablo — one frame from the HDMI capture card ("USB Video", 640x480).
#   tools/grab.sh [OUT.png] [SKIP]      SKIP: frames dropped first (default 5)
#
# SPDX-License-Identifier: GPL-3.0-or-later
OUT=${1:-build/grab.png}
SKIP=${2:-5}
mkdir -p "$(dirname "$OUT")"
ffmpeg -hide_banner -loglevel error -y -f avfoundation -framerate 30 -video_size 640x480 -pixel_format uyvy422 \
    -i "USB Video:none" -vf "select=gte(n\,$SKIP)" -frames:v 1 -update 1 "$OUT" && echo "$OUT"
