/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The board's settings: the sound output (HDMI or the board's I2S DAC,
 * switched while the game plays) and the mouse's speed. The game's own
 * settings stay in its diablo.ini; these are /diablo/frank.cfg, one
 * key=value a line, written whenever one changes in the game's Options
 * menu (Esc or F12).
 */
#include "dx_settings.h"

#include <stdio.h>
#include <string.h>

#include "dx_audio.h"
#include "frank/video.h"

#define CFG "/diablo/frank.cfg"

static int mouse = 10;
static int invert = 1;   /* the mouse's up and down swapped: on, so the pointer follows the hand */
/* the outputs' volumes, 0..16: the DAC 12 dB down, as its line output
 * clipped a line input from the game's full-scale mix */
#define VOL_HDMI_DEFAULT 16
#define VOL_DAC_DEFAULT 4

static void save(void) {
    FILE *f = fopen(CFG, "w");
    if (!f) {
        printf("settings: cannot write " CFG "\n");
        return;
    }
    fprintf(f, "audio=%s\nhdmivolume=%d\ndacvolume=%d\nmouse=%d\nmouseinvert=%d\n",
            dx_audio_output() == DX_AUDIO_OUT_I2S ? "i2s" : "hdmi", dx_audio_volume(DX_AUDIO_OUT_HDMI),
            dx_audio_volume(DX_AUDIO_OUT_I2S), mouse, invert);
    fclose(f);
}

void dx_settings_load(void) {
    dx_audio_set_volume(DX_AUDIO_OUT_HDMI, VOL_HDMI_DEFAULT);
    dx_audio_set_volume(DX_AUDIO_OUT_I2S, VOL_DAC_DEFAULT);
    FILE *f = fopen(CFG, "r");
    if (!f) return;
    char line[64];
    int v;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "audio=i2s", 9)) dx_audio_set_output(DX_AUDIO_OUT_I2S);
        else if (!strncmp(line, "audio=hdmi", 10)) dx_audio_set_output(DX_AUDIO_OUT_HDMI);
        else if (sscanf(line, "hdmivolume=%d", &v) == 1)
            dx_audio_set_volume(DX_AUDIO_OUT_HDMI, v);
        else if (sscanf(line, "dacvolume=%d", &v) == 1)
            dx_audio_set_volume(DX_AUDIO_OUT_I2S, v);
        else if (sscanf(line, "mouseinvert=%d", &v) == 1)
            invert = v != 0;
        else if (sscanf(line, "mouse=%d", &v) == 1)
            mouse = v < DX_MOUSE_MIN ? DX_MOUSE_MIN : v > DX_MOUSE_MAX ? DX_MOUSE_MAX : v;
    }
    fclose(f);
    printf("settings: sound on %s at %d/16, mouse %d.%dx%s\n", dx_settings_output_name(),
           dx_audio_volume(dx_audio_output()), mouse / 10, mouse % 10, invert ? ", inverted" : "");
}

const char *dx_settings_output_name(void) { return dx_audio_output() == DX_AUDIO_OUT_I2S ? "I2S DAC" : "HDMI"; }

void dx_settings_next_output(void) {
    dx_audio_set_output(dx_audio_output() == DX_AUDIO_OUT_I2S ? DX_AUDIO_OUT_HDMI : DX_AUDIO_OUT_I2S);
    save();
}

int dx_settings_mouse(void) { return mouse; }

void dx_settings_set_mouse(int tenths) {
    tenths = tenths < DX_MOUSE_MIN ? DX_MOUSE_MIN : tenths > DX_MOUSE_MAX ? DX_MOUSE_MAX : tenths;
    if (tenths == mouse) return;
    mouse = tenths;
    save();
}

int dx_settings_mouse_invert(void) { return invert; }

void dx_settings_toggle_mouse_invert(void) {
    invert = !invert;
    save();
}

int dx_settings_volume(void) { return dx_audio_volume(dx_audio_output()); }

void dx_settings_set_volume(int v) {
    if (v == dx_settings_volume()) return;
    dx_audio_set_volume(dx_audio_output(), v);
    save();
}

/* DEL held at power-on (frank-sdk: plain DVI this boot, no HDMI sound): the
 * sound to the DAC, saved, so the next boots start in DVI too (FN, HDMI
 * only, keeps HDMI: no sound this boot) */
void dx_settings_dvi_check(void) {
    static bool done;
    if (done || !frank_video_dvi_forced()) return;
    done = true;
    if (dx_audio_output() != DX_AUDIO_OUT_HDMI) return;
    dx_audio_set_output(DX_AUDIO_OUT_I2S);
    if (dx_audio_output() != DX_AUDIO_OUT_I2S) return;
    save();
    printf("settings: DEL at power-on: sound on the I2S DAC, saved\n");
}
