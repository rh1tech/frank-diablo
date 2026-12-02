/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* The test harness (dx_harness.c): console / script commands. */

#ifndef DX_HARNESS_H
#define DX_HARNESS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* one command line; 1 if it was understood */
int dx_harness_command(const char *line);
/* from plat_pump_events: releases due keys and buttons */
void dx_harness_poll(void);
/* from plat_video_flip: frame statistics */
void dx_harness_frame(uint32_t frame);
uint32_t dx_harness_total_frames(void);
int dx_harness_key_code(const char *name);

/* game commands (dx_game.cpp): 1 if handled */
int dx_game_command(const char *line);
/* the screen to a file (host) or over the console (board) */
int dx_save_ppm(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* DX_HARNESS_H */
