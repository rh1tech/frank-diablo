/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What the SDL 1.2 subset (src/sdl) needs from a platform: the board
 * (src/port/plat_frank.c) or the host test build (host/plat_host.c).
 * Input goes the other way, through FSDL_KeyEvent & co (SDL.h).
 */

#ifndef FSDL_PLAT_H
#define FSDL_PLAT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint32_t plat_ticks_ms(void);
void plat_delay_ms(uint32_t ms);

/* The 8-bit screen: w x h pixels, pitch w. The game draws straight into it
 * (SDL1_FORCE_DIRECT_RENDER) and plat_video_flip() shows it; afterwards it
 * may return another buffer to draw the next frame into. */
uint8_t *plat_video_init(int w, int h);
uint8_t *plat_video_flip(void);
/* colours[first .. first + n - 1], as r, g, b, unused */
void plat_video_set_palette(const uint8_t *colors, int first, int n);

/* Called from SDL_PollEvent when the queue is empty: feed new input. */
void plat_pump_events(void);

#ifdef __cplusplus
}
#endif

#endif /* FSDL_PLAT_H */
