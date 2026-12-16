/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The board's settings (dx_settings.c): the sound output, the mouse's
 * sensitivity and its inverted up and down, in /diablo/frank.cfg, set from the game's own Options menu (Esc,
 * or F12: devilutionX/Source/gamemenu.cpp).
 */
#ifndef DX_SETTINGS_H
#define DX_SETTINGS_H

#ifdef __cplusplus
extern "C" {
#endif

#define DX_MOUSE_MIN 3    /* the mouse's speed in tenths: 0.3x .. 3.0x */
#define DX_MOUSE_MAX 30

/* frank.cfg read and applied (the card mounted, before the sound starts) */
void dx_settings_load(void);
/* From the input poll: after DEL at power-on (DVI), every setting to its default, saved */
void dx_settings_dvi_check(void);
/* the bench: restart as a start that hung with the settings' clocks */
void dx_settings_hang(void);
/* the game ran (plat_frank.c): a start with the settings' clocks counts as good */
void dx_settings_boot_ok(void);
/* FRANK Options' clocks entry: its text, and the next preset (from the next start) */
const char *dx_settings_clocks_name(void);
void dx_settings_next_clocks(void);
/* FRANK Options' voltage entry: its text, and the next voltage (from the next start) */
const char *dx_settings_vreg_name(void);
void dx_settings_next_vreg(void);

/* the sound output: its name ("HDMI", "I2S DAC"); the next one, now */
const char *dx_settings_output_name(void);
void dx_settings_next_output(void);

/* the volume of the output in use, 0..16 (each output keeps its own) */
int dx_settings_volume(void);
void dx_settings_set_volume(int vol);

/* the mouse's up and down swapped (1, the default) or not */
int dx_settings_mouse_invert(void);
void dx_settings_toggle_mouse_invert(void);

/* the mouse's speed (sensitivity), in tenths */
int dx_settings_mouse(void);
void dx_settings_set_mouse(int tenths);

#ifdef __cplusplus
}
#endif

#endif
