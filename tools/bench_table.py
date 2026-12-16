#!/usr/bin/env python3
# frank-diablo — the table of a board_perfbench.txt log: per window (its
# "mark"), fps, the draw / logic / audio split, the worst frame.
#   tools/bench_table.py LOG [LOG2]     two logs: side by side, with the gain
# SPDX-License-Identifier: GPL-3.0-or-later
import re, sys

def parse(path):
    # after a "mark" the first PERF report is the time before it (a perf
    # reset: the level load and all); the window is the second
    rows, label, split, seen = {}, None, None, 0
    for line in open(path, errors="replace"):
        m = re.search(r"ERR mark (\S+)", line)
        if m:
            label = m.group(1); split = None; seen = 0; continue
        m = re.search(r"PERF per frame: draw (\d+) us logic (\d+) us audio (\d+) us", line)
        if m: split = tuple(int(x) for x in m.groups())
        m = re.search(r"PERF (\d+) frames: \d+ us/frame \(([\d.]+) fps\).*worst (\d+) us", line)
        if m and label:
            seen += 1
            if seen == 2:
                rows[label] = (float(m.group(2)), split, int(m.group(3)) // 1000)
                label = None
    return rows

a = parse(sys.argv[1]); b = parse(sys.argv[2]) if len(sys.argv) > 2 else None
for k in a:
    fps, sp, worst = a[k]
    s = "%-18s %5.1f fps  draw %5.1f logic %4.1f audio %4.1f ms  worst %3d ms" % (
        k, fps, sp[0] / 1000 if sp else 0, sp[1] / 1000 if sp else 0, sp[2] / 1000 if sp else 0, worst)
    if b and k in b:
        s += "   ->  %5.1f fps (%+.1f)" % (b[k][0], b[k][0] - fps)
    print(s)
