/*
 * frank-diablo — host test build entry point.
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   frank-diablo-host [engine options...]     (from the repository root)
 * The game folder is host/data/ (DIABDAT.MPQ, diablo.ini, saves), the
 * assets devilutionX/Packaging/resources/assets/ (DX_DATA / DX_ASSETS
 * override them).
 */

#include <stdio.h>
#include <stdlib.h>

#include "dx_fcache.h"
#include "dx_main.h"

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *base = getenv("DX_DATA") ? getenv("DX_DATA") : "host/data/";
    const char *assets = getenv("DX_ASSETS") ? getenv("DX_ASSETS") : "devilutionX/Packaging/resources/assets/";
    dx_fcache_init(0);
    return dx_game_main(base, assets, argc - 1, argv + 1);
}
