#!/usr/bin/env python3
#
# frank-diablo — packs devilutionX's own assets into the image built into
# the firmware (read in place from flash by src/port/dx_romfs.c, as /rom/).
#   tools/mkromfs.py ASSET_DIR OUT.bin
#
# Kept: what a Diablo (not Hellfire) game uses, in the Latin font pages.
# Dropped: the touch-screen PNGs (SDL2 only), Hellfire's files, the
# multiplayer arenas, the fonts of other scripts and the emoji, and the
# widescreen extensions of the backgrounds ("*w.clx": optional, never
# seen at 640x480; 2.5 MB of flash better spent on the asset cache).
#
# Format (little endian): "DXRF", count, then count entries of
# (name offset, data offset, size), then the names (NUL-terminated), then
# the data, each file 4-byte aligned. Offsets are from the image start.
#
# SPDX-License-Identifier: GPL-3.0-or-later
import os, struct, sys

src, out = sys.argv[1], sys.argv[2]

KEEP_FONT_PAGES = ("-00.clx", "-01.clx", "-20.clx")


def keep(rel):
    if rel.endswith(".png"):
        return False
    if rel.startswith(("nlevels/", "arena/")):
        return False
    base = os.path.basename(rel)
    if base.startswith(("hf_", "hellfire")):
        return False
    if rel.startswith(("gendata/", "ui_art/")) and base.endswith("w.clx"):
        return False
    if rel.startswith("fonts/") and rel.endswith(".clx"):
        return rel.endswith(KEEP_FONT_PAGES)
    return True


files = []
for root, _, names in os.walk(src):
    for n in sorted(names):
        full = os.path.join(root, n)
        rel = os.path.relpath(full, src).replace(os.sep, "/")
        if n.startswith(".") or not keep(rel):
            continue
        files.append((rel, open(full, "rb").read()))
files.sort()

head = 8 + 12 * len(files)
names = b"".join(r.encode() + b"\0" for r, _ in files)
pos = (head + len(names) + 3) & ~3
entries, blobs = [], []
name_pos = head
for rel, data in files:
    entries.append(struct.pack("<III", name_pos, pos, len(data)))
    name_pos += len(rel) + 1
    pad = (-len(data)) & 3
    blobs.append(data + b"\0" * pad)
    pos += len(data) + pad
img = b"DXRF" + struct.pack("<I", len(files)) + b"".join(entries) + names
img += b"\0" * (((len(img) + 3) & ~3) - len(img))
img += b"".join(blobs)
open(out, "wb").write(img)
print("romfs: %d files, %d KB -> %s" % (len(files), len(img) // 1024, out))
