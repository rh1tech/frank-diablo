#!/usr/bin/env python3
#
# frank-diablo — from wherever the menus are to the first hero's saved game,
# looking at the screen before every key (the exact frame, "shot"): the
# title, the main menu, the hero list and "Save File Exists" are told apart
# by comparing the frame with tools/ref/*.png (80x60 grey). Ends when
# "where" reports a level with the hero standing.
#   tools/enter_game.py [TIMEOUT_S]
#
# SPDX-License-Identifier: GPL-3.0-or-later
import os, re, sys, time

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(__file__))
import console  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
SHOT = os.path.join(HERE, "..", "build", "board", "enter.png")
REFS = {k: np.asarray(Image.open(os.path.join(HERE, "ref", k + ".png")), dtype=np.float32)
        for k in ("title", "mainmenu", "herolist", "savefile")}
# the key each screen takes on the way in (the hero list's first entry, Load Game)
KEYS = {"title": "space", "mainmenu": "return", "herolist": "return", "savefile": "return"}


def run(port, line, until, secs):
    port.write(("~C %s~" % line).encode())
    end, buf = time.time() + secs, ""
    while time.time() < end:
        d = port.read()
        if d:
            buf += d.decode("latin-1").replace("\r", "")
            if re.search(until, buf):
                return buf
        else:
            time.sleep(0.05)
    return buf


def screen():
    port = console.Port(wait=30)
    console.shot(port, SHOT)
    port.s and port.s.close()
    im = np.asarray(Image.open(SHOT).convert("L").resize((80, 60)), dtype=np.float32)
    if im.mean() < 4:
        return "black", 0
    best = min(REFS, key=lambda k: np.abs(im - REFS[k]).mean())
    return best, np.abs(im - REFS[best]).mean()


def main():
    deadline = time.time() + float(sys.argv[1] if len(sys.argv) > 1 else 300)
    unknown = 0
    while time.time() < deadline:
        port = console.Port(wait=30)
        w = run(port, "where", r"WHERE [^\n]*\n|ERR where", 3)
        port.s and port.s.close()
        if re.search(r"WHERE level \d+ .*mode 0", w):
            print(w.strip().splitlines()[-1])
            return 0
        if "WHERE level" in w or "not running" in w:
            time.sleep(2)  # loading, or the welcome
            continue
        name, dist = screen()
        print("screen: %s (%.1f)" % (name, dist), flush=True)
        if name == "black" or dist > 8:
            unknown += 1
            if unknown >= 4:  # still not a menu: a video (the intro plays after a while on the menu): skipped
                port = console.Port(wait=30)
                run(port, "key space", r"OK", 2)
                port.s and port.s.close()
                unknown = 0
            time.sleep(1.5)  # a fade, an intro, or unknown: look again
            continue
        unknown = 0
        port = console.Port(wait=30)
        run(port, "key " + KEYS[name], r"OK", 2)
        port.s and port.s.close()
        time.sleep(2.5 if name != "savefile" else 5)
    print("TIMEOUT")
    return 1


if __name__ == "__main__":
    sys.exit(main())
