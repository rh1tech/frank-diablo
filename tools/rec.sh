#!/bin/bash
# frank-diablo — record the HDMI output (the "USB Video" capture card, with
# the "USB Digital Audio" sound) to an MP4.
#   tools/rec.sh OUT.mp4 SECONDS [--bg]
# --bg: starts the recording and returns at once (for tools/play.py "local"
# steps: the script goes on driving the game while it records).
#
# SPDX-License-Identifier: GPL-3.0-or-later
OUT=${1:?usage: rec.sh OUT.mp4 SECONDS [--bg]}
SECS=${2:-10}
mkdir -p "$(dirname "$OUT")"
cmd=(ffmpeg -hide_banner -loglevel error -y -f avfoundation -framerate 30 -video_size 640x480 -pixel_format uyvy422
     -i "USB Video:USB Digital Audio" -t "$SECS" -c:v libx264 -preset veryfast -crf 20
     -pix_fmt yuv420p -c:a aac -b:a 128k "$OUT")
if [ "$3" = --bg ]; then
    nohup "${cmd[@]}" > "${OUT%.mp4}.log" 2>&1 < /dev/null &
    echo "recording $OUT ($SECS s) in the background"
else
    "${cmd[@]}" && echo "$OUT"
fi
