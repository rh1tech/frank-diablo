/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The welcome screen (dx_welcome.c): from the board's start to the game's
 * first frame, in the 640x480 frame the game draws into later.
 */
#ifndef DX_WELCOME_H
#define DX_WELCOME_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* the log's colours */
enum { WELCOME_TEXT, WELCOME_DIM, WELCOME_GOLD, WELCOME_RED };

/* The screen and its palette, once the scan-out runs. */
void welcome_init(void);
/* The game's own logo from the MPQ (ui_art\logo.pcx), animated, in its
 * palette, from now on; the screen's time counts from here. */
void welcome_logo(const char *mpq_path);
/* An error screen in place of the log (what is wrong, what to do; the
 * hints may be NULL), kept until welcome_error_clear(). */
void welcome_error(const char *title, const char *hint1, const char *hint2);
void welcome_error_clear(void);
/* A line of the boot log, in the panel (the last lines shown). */
void welcome_log(int colour, const char *text);
/* The logo a frame on (about 20 a second, behind the beam): call it from
 * every wait of the boot. */
void welcome_tick(void);
/* The logo's frames freed: the game's heap from here (the picture stays). */
void welcome_end(void);
/* "shot" on the console while the welcome is up (USB console builds) */
void welcome_shot(void);
/* How long the screen has been up. */
uint32_t welcome_shown_ms(void);

#ifdef __cplusplus
}
#endif

#endif
