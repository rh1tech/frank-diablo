/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef DX_MAIN_H
#define DX_MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* base: the game folder, with a trailing '/'; assets: devilutionX's asset
 * folder, with a trailing '/'; argv: extra engine options (--demo 0 ...) */
int dx_game_main(const char *base, const char *assets, int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif /* DX_MAIN_H */
