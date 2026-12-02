#!/usr/bin/env python3
#
# frank-diablo — flicker check on the real HDMI output. The game is paused
# (the scene stays still, but the board goes on drawing every frame), N
# frames are captured from the "USB Video" card, and every frame is
# compared with the per-pixel median of all of them: in a still scene a
# frame that differs (a sprite, the cursor, a panel or text missing or
# half drawn) is flicker. Prints each bad frame and the size of the change.
#   tools/flicker.py [SECONDS] [OUT_DIR]     (the game must be paused)
#
# SPDX-License-Identifier: GPL-3.0-or-later
import os, subprocess, sys
import numpy as np

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 4
out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.environ.get("DX_MEDIA", "build"), "flicker_%d" % int(__import__("time").time()))
os.makedirs(out, exist_ok=True)
raw = subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "avfoundation", "-framerate", "30",
                      "-video_size", "640x480", "-pixel_format", "uyvy422", "-i", "USB Video:none", "-t", str(secs), "-f", "rawvideo",
                      "-pix_fmt", "gray", "-"], capture_output=True).stdout
n = len(raw) // (640 * 480)
frames = np.frombuffer(raw[:n * 640 * 480], dtype=np.uint8).reshape(n, 480, 640).astype(np.int16)
frames = frames[3:]  # the card's first frames are often stale
median = np.median(frames, axis=0)
# the capture is compressed: small differences are noise
NOISE, MIN_PIXELS = 40, 60
bad = 0
for i, f in enumerate(frames):
    diff = np.abs(f - median) > NOISE
    count = int(diff.sum())
    if count >= MIN_PIXELS:
        ys, xs = np.nonzero(diff)
        print("frame %3d: %6d pixels differ, in x %d..%d y %d..%d" % (i, count, xs.min(), xs.max(), ys.min(), ys.max()))
        bad += 1
        try:
            from PIL import Image
            Image.fromarray(f.astype(np.uint8)).save(os.path.join(out, "bad_%03d.png" % i))
        except ImportError:
            pass
print("FLICKER %d of %d frames differ from the still picture" % (bad, len(frames)))
