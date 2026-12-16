#!/usr/bin/env python3
# frank-diablo — each PROFBEGIN..PROFEND block of a log into LOG.N, with the
# "mark" before it as its name; then tools/prof.py on each.
#   tools/prof_split.py LOG [ELF] [TOP]
# SPDX-License-Identifier: GPL-3.0-or-later
import re, subprocess, sys
log = sys.argv[1]; extra = sys.argv[2:]
label, cur, n = "?", None, 0
for line in open(log, errors="replace"):
    m = re.search(r"ERR mark (\S+)", line)
    if m: label = m.group(1)
    if "PROFBEGIN" in line:
        n += 1; cur = open("%s.%d" % (log, n), "w"); cur.write("# %s\n" % label)
    if cur:
        cur.write(line)
        if "PROFEND" in line:
            cur.close(); print("== %s" % label, flush=True)
            subprocess.run([sys.executable, "tools/prof.py", "%s.%d" % (log, n)] + extra); cur = None
