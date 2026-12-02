/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Sound output: HDMI or I2S (dx_audio.c). */

#ifndef DX_AUDIO_H
#define DX_AUDIO_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DX_AUDIO_OUT_HDMI 0
#define DX_AUDIO_OUT_I2S 1

void dx_audio_start(void);
/* HDMI or the I2S DAC, while the game runs (before dx_audio_start too) */
void dx_audio_set_output(int out);
int dx_audio_output(void);
/* I2S silent while the flash is written (dx_fcache.c) */
void dx_audio_flash_quiet(bool quiet);
/* an output's volume, 0..16 (16: as mixed) */
void dx_audio_set_volume(int out, int vol);
int dx_audio_volume(int out);
/* mix ahead of the playback (core 1, or the game thread) */
void dx_audio_pump(void);
/* core 0's part each frame (the whole mix when core 1 does not do it) */
void dx_audio_service(void);
void dx_audio_use_core1(bool on);
bool dx_audio_on_core1(void);

#ifdef __cplusplus
}
#endif

#endif /* DX_AUDIO_H */
