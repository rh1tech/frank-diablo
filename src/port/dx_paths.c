/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * SDL_GetBasePath / SDL_GetPrefPath for the engine (utils/paths.cpp): the
 * game's folder (the MPQs, diablo.ini, the saves), set by dx_main.
 */

#include <stdlib.h>
#include <string.h>

const char *dx_base_path = "/diablo/";

char *SDL_GetBasePath(void) { return strdup(dx_base_path); }

char *SDL_GetPrefPath(const char *org, const char *app) {
    (void)org;
    (void)app;
    return strdup(dx_base_path);
}
