#!/usr/bin/env python3
#
# frank-diablo — adds the modification banner to upstream files we changed.
#   tools/mark_mod.py FILE...
#
# The Sustainable Use License of devilutionX asks that its notices stay; the
# banner goes on the first line, everything after it is untouched. Each
# change itself is marked "frank-diablo:" (and is in #ifdef FRANK_DIABLO).
#
# SPDX-License-Identifier: GPL-3.0-or-later
import sys

BANNER = '// Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:".\n'
C_BANNER = '/* Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:". */\n'

for path in sys.argv[1:]:
    text = open(path, encoding="utf-8", errors="surrogateescape").read()
    if text.startswith(BANNER) or text.startswith(C_BANNER):
        continue
    banner = C_BANNER if path.endswith((".c", ".h")) else BANNER
    open(path, "w", encoding="utf-8", errors="surrogateescape").write(banner + text)
    print("marked", path)
