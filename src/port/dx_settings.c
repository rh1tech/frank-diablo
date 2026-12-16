/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The board's settings: the sound output (HDMI or the board's I2S DAC,
 * switched while the game plays), the mouse's speed, the core voltage, the
 * PSRAM's and the flash's clocks. The game's own settings stay in its diablo.ini; these are
 * /diablo/frank.cfg, one key=value a line, written whenever one changes in
 * the game's Options menu (Esc or F12).
 *
 * The clocks, as frank-idtech1, frank-nes and frank-genesis have them: the
 * image starts at the safe ones, 504 / 66 / 66 MHz (CPU / PSRAM / flash;
 * the CPU's 504 is the build's: the picture runs from it); the settings'
 * (504 / 126 / 126 by default, each at most the board's tuned top) are put
 * to work when the settings are read, before the sound starts, and the
 * PSRAM is tested at them. A clock that does not work must not lock the
 * board out: while a start with them is on trial, watchdog scratch 3 says
 * so; the game running two seconds ends the trial. A start that hangs or
 * crashes before then comes back with the mark set, and the settings go to
 * the safe clocks, as after a failed PSRAM test.
 *
 * The core voltage: the build's (1.65 V at 504 MHz, 1.70 V on Z0, where
 * 1.65 V restarted now and then on a user's board) until FRANK Options'
 * "Voltage" picks another, set when the settings are read, before the
 * memories' clocks. One below the build's starts on trial too: a start that
 * does not finish comes back at the build's. DEL held at power-on
 * (frank-sdk: plain DVI) puts every setting back to its default, saved.
 */
#include "dx_settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dx_audio.h"
#include "frank/clocks.h"
#include "frank/platform.h"
#include "frank/psram.h"
#include "frank/video.h"
#include "hardware/clocks.h"
#include "hardware/structs/qmi.h"
#include "hardware/timer.h"
#include "hardware/vreg.h"
#include "hardware/watchdog.h"
#include "hardware/xip_cache.h"

#define CFG "/diablo/frank.cfg"

#define MOUSE_DEFAULT 10
#define INVERT_DEFAULT 1
static int mouse = MOUSE_DEFAULT;
static int invert = INVERT_DEFAULT;   /* the mouse's up and down swapped: on, so the pointer follows the hand */

/* the memories' clocks, MHz at most: the settings' and the image's own */
#define MEM_DEFAULT 126
#define MEM_SAFE 66
static int psram_mhz = MEM_DEFAULT, flash_mhz = MEM_DEFAULT;
/* the core voltage, mV: the settings' (0: the build's, FRANK_VREG). The
 * entry offers 1.60 V and up; 1.50 V is only ever a 252 MHz build's */
static int vreg_mv;
static const struct {
    int mv;
    unsigned vreg;
} vregs[] = {{1500, VREG_VOLTAGE_1_50}, {1600, VREG_VOLTAGE_1_60}, {1650, VREG_VOLTAGE_1_65},
             {1700, VREG_VOLTAGE_1_70}, {1800, VREG_VOLTAGE_1_80}};
#define VREG_COUNT ((int)(sizeof(vregs) / sizeof(vregs[0])))
#define VREG_MENU_FIRST 1
/* watchdog scratch 3 (frank-sdk keeps 0, 5 and 6; dx_malloc.c 1 and 2): a
 * start on trial with the settings' clocks */
#define TRIAL_SCRATCH 3
#define TRIAL_MARK 0x44580001u /* "DX" */
static bool on_trial;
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
    fprintf(f, "audio=%s\nhdmivolume=%d\ndacvolume=%d\nmouse=%d\nmouseinvert=%d\npsram_mhz=%d\nflash_mhz=%d\nvreg_mv=%d\n",
            dx_audio_output() == DX_AUDIO_OUT_I2S ? "i2s" : "hdmi", dx_audio_volume(DX_AUDIO_OUT_HDMI),
            dx_audio_volume(DX_AUDIO_OUT_I2S), mouse, invert, psram_mhz, flash_mhz, vreg_mv);
    fclose(f);
}

/* the memories' tops: the board file's tuned speeds at its own clock, 133
 * and 66 MHz without */
static int psram_top(void) {
#if defined(FRANK_BOARD_PSRAM_MHZ) && defined(FRANK_BOARD_CPU_MHZ)
    if (FRANK_CPU_MHZ == FRANK_BOARD_CPU_MHZ) return FRANK_BOARD_PSRAM_MHZ;
#endif
    return 133;
}
static int flash_top(void) {
#if defined(FRANK_BOARD_FLASH_MHZ) && defined(FRANK_BOARD_CPU_MHZ)
    if (FRANK_CPU_MHZ == FRANK_BOARD_CPU_MHZ) return FRANK_BOARD_FLASH_MHZ;
#endif
    return 66;
}
static void default_clocks(void) {
    psram_mhz = MEM_DEFAULT < psram_top() ? MEM_DEFAULT : psram_top();
    flash_mhz = MEM_DEFAULT < flash_top() ? MEM_DEFAULT : flash_top();
}
static bool clocks_safe(void) { return psram_mhz <= MEM_SAFE && flash_mhz <= MEM_SAFE; }

/* the PSRAM and the flash re-timed for clk_sys, at most these speeds: the
 * board file's flash read delay at its own clock and speed, the rule's
 * otherwise. Core 1 only runs SRAM code meanwhile; nothing reads the PSRAM
 * by DMA before the sound starts. */
static void set_clocks(int psram, int flash) {
    const uint32_t sys = clock_get_hz(clk_sys);
    int rx = -1;
#if defined(FRANK_BOARD_FLASH_RXDELAY) && defined(FRANK_BOARD_FLASH_MHZ) && defined(FRANK_BOARD_CPU_MHZ)
    if (sys == FRANK_BOARD_CPU_MHZ * 1000000u && flash >= FRANK_BOARD_FLASH_MHZ) rx = FRANK_BOARD_FLASH_RXDELAY;
#endif
    xip_cache_clean_all(); /* nothing written back to the PSRAM at the new timing but new data */
    frank_flash_set_timing(sys, (unsigned)flash, rx);
    frank_psram_retime((unsigned)psram);
}

/* a pattern and its inverse over a block of the PSRAM, past the cache */
#define TEST_BYTES (256u * 1024u)
static bool psram_test(void) {
    uint32_t *buf = malloc(TEST_BYTES);
    if (!buf || (uintptr_t)buf < FRANK_PSRAM_BASE) {
        free(buf);
        return true; /* nothing to test with */
    }
    volatile uint32_t *u = (volatile uint32_t *)((uintptr_t)buf - FRANK_PSRAM_BASE + FRANK_PSRAM_NOCACHE);
    bool ok = true;
    for (uint32_t inv = 0; inv < 2 && ok; inv++) {
        for (unsigned i = 0; i < TEST_BYTES / 4; i++) u[i] = (i * 0x9E3779B9u + 0x5A5A0F0Fu) ^ -inv;
        for (unsigned i = 0; i < TEST_BYTES / 4 && ok; i++) ok = u[i] == ((i * 0x9E3779B9u + 0x5A5A0F0Fu) ^ -inv);
    }
    xip_cache_invalidate_range((uintptr_t)buf - XIP_BASE, TEST_BYTES);
    free(buf);
    return ok;
}

/* the memories' clocks as the QMI runs them: "PSRAM 126 / flash 126" */
static void print_mem_clocks(void) {
    const unsigned sys = (unsigned)(clock_get_hz(clk_sys) / 1000000);
    const unsigned d0 = (qmi_hw->m[0].timing & QMI_M0_TIMING_CLKDIV_BITS) >> QMI_M0_TIMING_CLKDIV_LSB;
    const unsigned d1 = (qmi_hw->m[1].timing & QMI_M1_TIMING_CLKDIV_BITS) >> QMI_M1_TIMING_CLKDIV_LSB;
    printf("clocks: running CPU %u, PSRAM %u, flash %u MHz\n", sys, d1 ? sys / d1 : 0, d0 ? sys / d0 : 0);
}

/* a voltage's mV (0: not one of the table's), and the table's entry of mV (-1: none) */
static int vreg_to_mv(unsigned v) {
    for (int i = 0; i < VREG_COUNT; i++)
        if (vregs[i].vreg == v) return vregs[i].mv;
    return 0;
}
static int vreg_index(int mv) {
    for (int i = 0; i < VREG_COUNT; i++)
        if (vregs[i].mv == mv) return i;
    return -1;
}
static int build_mv(void) { return vreg_to_mv(FRANK_VREG); }
/* the voltage the next start runs at */
static int want_mv(void) { return vreg_mv ? vreg_mv : build_mv(); }

/* the core at a voltage, at the clock it runs (frank-sdk clocks.c's
 * set_voltage: the 1.30 V ceiling off for one above it, then a settle) */
static void set_vreg(int mv) {
    const int i = vreg_index(mv);
    if (i < 0) return;
    if (vregs[i].vreg > VREG_VOLTAGE_1_30) vreg_disable_voltage_limit();
    vreg_set_voltage((enum vreg_voltage)vregs[i].vreg);
    busy_wait_ms(10);
}

/* the settings' voltage, ahead of the memories' clocks; one below the
 * build's on trial, the build's after a start on trial that did not finish */
static void start_vreg(uint32_t mark) {
    if (vreg_mv && vreg_index(vreg_mv) < 0) vreg_mv = 0;   /* not one of the table's: the build's */
    if (!vreg_mv || vreg_mv == vreg_to_mv(vreg_get_voltage())) return;
    if (vreg_mv < build_mv()) {
        if (mark == TRIAL_MARK) {
            printf("settings: the last start at %d mV did not finish: back to %d mV\n", vreg_mv, build_mv());
            vreg_mv = 0;
            save();
            return;
        }
        watchdog_hw->scratch[TRIAL_SCRATCH] = TRIAL_MARK;
        on_trial = true;
    }
    set_vreg(vreg_mv);
    printf("settings: the core at %d mV (the build's %d)\n", vreg_to_mv(vreg_get_voltage()), build_mv());
}

/* the settings' clocks to work (on trial), or the safe ones after a start
 * that did not finish with them */
static void start_clocks(uint32_t mark) {
    if (psram_mhz > psram_top()) psram_mhz = psram_top();
    if (flash_mhz > flash_top()) flash_mhz = flash_top();
    if (psram_mhz < MEM_SAFE) psram_mhz = MEM_SAFE;
    if (flash_mhz < MEM_SAFE) flash_mhz = MEM_SAFE;
    if (clocks_safe()) return;
    if (mark == TRIAL_MARK) {
        printf("clocks: the last start at %d / %d MHz (PSRAM / flash) did not finish: back to %d / %d\n", psram_mhz,
               flash_mhz, MEM_SAFE, MEM_SAFE);
        psram_mhz = flash_mhz = MEM_SAFE;
        save();
        return;
    }
    watchdog_hw->scratch[TRIAL_SCRATCH] = TRIAL_MARK; /* a hang from here: the safe clocks next time */
    on_trial = true;
    set_clocks(psram_mhz, flash_mhz);
    if (!psram_test()) {
        printf("clocks: the PSRAM failed its test at %d MHz: back to %d / %d\n", psram_mhz, MEM_SAFE, MEM_SAFE);
        set_clocks(MEM_SAFE, MEM_SAFE);
        psram_mhz = flash_mhz = MEM_SAFE;
        save();
    }
    print_mem_clocks();
}

/* FRANK Options' "Clocks P/F" entry: the PSRAM / flash speeds from the next
 * start, round the board's presets (66/66 the safe ones, 126/126 the
 * default, the board file's tuned tops: the M2's 168/126) */
const char *dx_settings_clocks_name(void) {
    static char name[24];
    snprintf(name, sizeof(name), "Clocks %d/%d", psram_mhz, flash_mhz);
    return name;
}

void dx_settings_next_clocks(void) {
    int p[3], f[3], n = 0;
    const int dp = MEM_DEFAULT < psram_top() ? MEM_DEFAULT : psram_top();
    const int df = MEM_DEFAULT < flash_top() ? MEM_DEFAULT : flash_top();
    const int cand[3][2] = {{MEM_SAFE, MEM_SAFE}, {dp, df}, {psram_top(), flash_top()}};
    for (int i = 0; i < 3; i++) {
        bool seen = false;
        for (int k = 0; k < n; k++) seen = seen || (p[k] == cand[i][0] && f[k] == cand[i][1]);
        if (!seen) p[n] = cand[i][0], f[n] = cand[i][1], n++;
    }
    int cur = -1;
    for (int k = 0; k < n; k++)
        if (p[k] == psram_mhz && f[k] == flash_mhz) cur = k;
    const int next = cur < 0 ? 1 % n : (cur + 1) % n;
    psram_mhz = p[next];
    flash_mhz = f[next];
    save();
    printf("settings: clocks %d / %d MHz (PSRAM / flash) from the next start\n", psram_mhz, flash_mhz);
}

/* FRANK Options' "Voltage" entry: the core voltage from the next start,
 * round 1.60, 1.65, 1.70 and 1.80 V (the build's: 1.65 V, Z0 1.70 V) */
const char *dx_settings_vreg_name(void) {
    static char name[24];
    const int mv = want_mv();
    snprintf(name, sizeof(name), "Voltage %d.%02d V", mv / 1000, mv % 1000 / 10);
    return name;
}

void dx_settings_next_vreg(void) {
    const int cur = vreg_index(want_mv());
    const int next = cur < VREG_MENU_FIRST || cur + 1 >= VREG_COUNT ? VREG_MENU_FIRST : cur + 1;
    vreg_mv = vregs[next].mv == build_mv() ? 0 : vregs[next].mv;
    save();
    printf("settings: the core at %d mV from the next start\n", want_mv());
}

/* the bench ("hang"): restart as a start that hung at the settings' clocks */
void dx_settings_hang(void) {
    printf("hang: restarting with the trial mark set\n");
    watchdog_hw->scratch[TRIAL_SCRATCH] = TRIAL_MARK;
    frank_reboot_clean(false);
}

/* the game ran two seconds (plat_frank.c): the clocks work */
void dx_settings_boot_ok(void) {
    if (!on_trial) return;
    on_trial = false;
    watchdog_hw->scratch[TRIAL_SCRATCH] = 0;
}

void dx_settings_load(void) {
    const uint32_t mark = watchdog_hw->scratch[TRIAL_SCRATCH];
    watchdog_hw->scratch[TRIAL_SCRATCH] = 0;
    dx_audio_set_volume(DX_AUDIO_OUT_HDMI, VOL_HDMI_DEFAULT);
    dx_audio_set_volume(DX_AUDIO_OUT_I2S, VOL_DAC_DEFAULT);
    default_clocks();
    FILE *f = fopen(CFG, "r");
    if (!f) {
        start_clocks(mark);
        printf("settings: defaults, clocks %u / %d / %d MHz (CPU / PSRAM / flash at most)\n",
               (unsigned)(clock_get_hz(clk_sys) / 1000000), psram_mhz, flash_mhz);
        return;
    }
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
        else if (sscanf(line, "psram_mhz=%d", &v) == 1)
            psram_mhz = v;
        else if (sscanf(line, "flash_mhz=%d", &v) == 1)
            flash_mhz = v;
        else if (sscanf(line, "vreg_mv=%d", &v) == 1)
            vreg_mv = v;
    }
    fclose(f);
    start_vreg(mark);
    start_clocks(mark);
    printf("settings: sound on %s at %d/16, mouse %d.%dx%s, clocks %u / %d / %d MHz (CPU / PSRAM / flash at most), core %d mV\n",
           dx_settings_output_name(), dx_audio_volume(dx_audio_output()), mouse / 10, mouse % 10,
           invert ? ", inverted" : "", (unsigned)(clock_get_hz(clk_sys) / 1000000), psram_mhz, flash_mhz,
           vreg_to_mv(vreg_get_voltage()));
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

/* DEL held at power-on (frank-sdk: plain DVI this boot, no HDMI sound):
 * every setting back to its default, saved, so the next boots start in DVI
 * too: the sound on the DAC (FN, HDMI only, keeps HDMI: no sound this
 * boot), its volumes, the mouse, and the build's voltage and the clocks
 * 504 / 126 / 126 from the next start */
void dx_settings_dvi_check(void) {
    static bool done;
    if (done || !frank_video_dvi_forced()) return;
    done = true;
    dx_audio_set_output(DX_AUDIO_OUT_I2S);
    dx_audio_set_volume(DX_AUDIO_OUT_HDMI, VOL_HDMI_DEFAULT);
    dx_audio_set_volume(DX_AUDIO_OUT_I2S, VOL_DAC_DEFAULT);
    mouse = MOUSE_DEFAULT;
    invert = INVERT_DEFAULT;
    default_clocks();
    vreg_mv = 0;
    save();
    printf("settings: DEL at power-on: DVI, every setting at its default (sound on %s, clocks %u / %d / %d MHz), saved\n",
           dx_settings_output_name(), (unsigned)(clock_get_hz(clk_sys) / 1000000), psram_mhz, flash_mhz);
}
