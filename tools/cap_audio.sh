#!/bin/bash
# frank-diablo — record the HDMI sound from the capture card ("USB Digital
# Audio") and print its level and main frequency.
#   tools/cap_audio.sh [OUT.wav] [SECONDS]
#
# SPDX-License-Identifier: GPL-3.0-or-later
OUT=${1:-build/audio.wav}
SECS=${2:-5}
mkdir -p "$(dirname "$OUT")"
ffmpeg -hide_banner -loglevel error -y -f avfoundation -i ":USB Digital Audio" -t "$SECS" \
    -ac 2 -ar 48000 "$OUT" || exit 1
python3 - "$OUT" <<'PY'
import sys, wave
import numpy as np
w = wave.open(sys.argv[1])
n, ch, rate = w.getnframes(), w.getnchannels(), w.getframerate()
a = np.frombuffer(w.readframes(n), dtype="<i2").reshape(-1, ch).astype(np.float64)
for c, name in enumerate(("L", "R")[:ch]):
    x = a[:, c]
    peak = np.abs(x).max() if len(x) else 0
    rms = np.sqrt(np.mean(x * x)) if len(x) else 0
    spec = np.abs(np.fft.rfft(x * np.hanning(len(x)))) if len(x) > 16 else np.zeros(1)
    f = np.argmax(spec[1:]) + 1 if len(spec) > 1 else 0
    print("%s %s: %.1f s @ %d Hz, peak %.1f dBFS, rms %.1f dBFS, main %.0f Hz" % (
        sys.argv[1], name, n / rate, rate, 20 * np.log10(max(peak, 1) / 32768),
        20 * np.log10(max(rms, 1) / 32768), f * rate / max(len(x), 1)))
PY
