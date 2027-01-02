/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * src/sdl/plat.h on the board:
 *  - time from the RP2350 timer;
 *  - the screen ("vmode"): by default the game draws into the SRAM frame
 *    (fast: no PSRAM writes) and the flip copies the finished frame to a
 *    front buffer in PSRAM that core 1 scans out (dx_video.c): nothing is
 *    ever seen half drawn (cursor, panels, text, sprites). The other modes
 *    scan out the SRAM frame while the game draws into it: in bands timed
 *    against the scan ("bands N") or in one pass ("direct": fastest,
 *    everything drawn in steps flickers);
 *  - input: the USB keyboard and mouse (USB_HID builds) and the console's
 *    harness commands (CDC builds).
 */

#include <stdio.h>
#include <string.h>

#include "SDL.h"
#include "dx_audio.h"
#include "dx_settings.h"
#include "dx_harness.h"
#include "dx_platform.h"
#include "dx_video.h"
#include "plat.h"
#include "pico/stdlib.h"
#include "hardware/dma.h"
#include "frank/video.h"
#include "hardware/watchdog.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/structs/xip_aux.h"
#include "hardware/sync.h"
#if DX_CONSOLE_USB
#include "cdc_xfer.h"
#endif
#include "frank/input.h"
#include "frank/platform.h"

uint32_t plat_ticks_ms(void) { return to_ms_since_boot(get_absolute_time()); }

/* where the frame time goes ("perf"): the drawing, the game logic, the
 * sound mixing */
uint32_t dx_time_us(void) { return time_us_32(); }
static uint32_t phase_us[3];
static const char *const phase_name[3] = {"draw", "logic", "audio"};
void dx_phase_add(int phase, uint32_t us) { phase_us[phase] += us; }

void plat_delay_ms(uint32_t ms) {
    uint32_t end = plat_ticks_ms() + ms;
    platform_watchdog_feed();
    dx_audio_service();
    while ((int32_t)(plat_ticks_ms() - end) < 0) tight_loop_contents();
}

/* ---- video --------------------------------------------------------- */

static uint8_t *back;
static int scr_w, scr_h;
static uint8_t pal_rgba[256][4] __attribute__((section(".psram_bss")));

/* the time between flips and in them, for "perf" */
static uint64_t perf_frame_us, perf_flip_us;
static uint32_t perf_frames, perf_worst_us;

#ifndef DX_VSYNC_COPY
#define DX_VSYNC_COPY 0
#endif

/* band drawing (engine/render/scrollrt.cpp, DrawGame): the view in bands
 * of this many rows, each drawn only while the scan is outside it */
#ifndef DX_BAND_ROWS
#define DX_BAND_ROWS 64 /* measured: no collision (no flicker); bigger bands wait for the scan longer */
#endif
static int band_rows = DX_BAND_ROWS;
static bool dual = false; /* "cores 1|2": the bands by both cores (no faster: the QSPI bus; they collide more) */
int dx_assets_in_ram = 1; /* "ramcopy on|off": cached assets copied to PSRAM when there is room */
int dx_view_replay = 1;   /* "replay on|off": the view recorded once, replayed per band */
int dx_band_interlace = 1; /* "interlace on|off": heaviest frames, view still: half the bands per frame */
int dx_tile_prefetch = 2; /* "prefetch 0|1|2": the next tile copied into SRAM ahead: off, by DMA, through the XIP stream (fastest) */
/* "sprefetch on|off": the sprites' frames streamed ahead too (when they fit
 * the buffer). Off: no faster (sprites are 2% of a frame), and drawn from the
 * one buffer they defeat clx_render.cpp's skip cache, keyed by the sprite's
 * address */
int dx_sprite_prefetch = 0;

enum { VMODE_PSRAM, VMODE_BANDS, VMODE_DIRECT };
static int vmode = VMODE_BANDS; /* the PSRAM front halves the frame rate: the QSPI bus */
static uint8_t *front_ps; /* the PSRAM front buffer (uncached alias) */
static int copy_dma = -1;  /* the channel copying the frame to the front */
static uint32_t copy_wait_us;

/* the copy to the front must be over before the game draws again
 * (engine/render/scrollrt.cpp DrawAndBlit, and every flip) */
void dx_frame_begin(void) {
    if (copy_dma < 0) return;
    uint32_t t0 = time_us_32();
    dma_channel_wait_for_finish_blocking((uint)copy_dma);
    copy_wait_us += time_us_32() - t0;
}

static void copy_to_front(void) {
    const uint32_t words = (uint32_t)scr_w * (uint32_t)scr_h / 4;
    if (copy_dma < 0) {
        copy_dma = dma_claim_unused_channel(false);
        if (copy_dma < 0) {
            memcpy(front_ps, dx_video_front(), (size_t)words * 4);
            return;
        }
    }
    dma_channel_config c = dma_channel_get_default_config((uint)copy_dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, true);
    dma_channel_configure((uint)copy_dma, &c, front_ps, dx_video_front(), words, true);
}
/* > 0: bands of that many rows; -1: straight into the scanned frame in one
 * pass (fastest, flickers); 0: drawn into the back buffer and copied */
int dx_band_rows(void) { return vmode == VMODE_BANDS && band_rows > 0 ? band_rows : 0; }
static uint32_t beam_wait_us;

/* Band drawing without flicker: a band (floor, then walls and sprites) must
 * be finished before the scan reaches it, or the scan shows its floor
 * without what stands on it (the top of a pillar vanishing for a frame).
 * A band is started only when the scan cannot get into it within the time
 * a band takes to draw (measured, plus a margin). Collisions (the scan
 * inside a band while it was drawn) are counted for "perf". */
static uint32_t band_us = 6000; /* the time a band takes, a running average */
/* per core: the band being drawn, the longest lately (decays: what the
 * margin is for) */
static struct {
    int band, y0, y1;
    uint32_t start_us, start_line;
    uint32_t peak_us;
} bstate[2] = {{-1, 0, 0, 0, 0, 6000}, {-1, 0, 0, 0, 0, 6000}};
static uint32_t collisions;
static spin_lock_t *band_lock;
/* the time each band (by its index: the same rows every frame) took last */
#define MAX_BANDS 16
static uint32_t band_last_us[MAX_BANDS];

static inline uint32_t beam(void) { return dx_video_beam(); }

static void input_mid_frame(void); /* core 0: the USB host and the pointer, between bands */

/* the scan's path from line l over n lines (cyclic) crosses [y0, y1) */
static bool path_hits(uint32_t l, uint32_t n, int y0, int y1) {
    if (n >= PSXV_TOTAL_LINES) return true;
    /* rows [y0, y1) as an arc (y0 may be a little negative: the padding);
     * the path is [l, l + n] */
    uint32_t start = (uint32_t)((y0 % PSXV_TOTAL_LINES + PSXV_TOTAL_LINES) % PSXV_TOTAL_LINES);
    uint32_t len = (uint32_t)(y1 - y0);
    uint32_t d = (start + PSXV_TOTAL_LINES - l) % PSXV_TOTAL_LINES; /* lines until the scan reaches y0 */
    if (d <= n) return true;                                       /* gets there in time */
    uint32_t inside = (l + PSXV_TOTAL_LINES - start) % PSXV_TOTAL_LINES;
    return inside < len;                                           /* already in it */
}

static void __not_in_flash_func(band_done)(void) {
    const int core = (int)get_core_num();
    if (bstate[core].band < 0) return;
    uint32_t dt = time_us_32() - bstate[core].start_us;
    band_us = (band_us * 7 + dt) / 8;
    uint32_t peak = bstate[core].peak_us;
    bstate[core].peak_us = dt > peak ? dt : peak - peak / 32;
    if (bstate[core].band < MAX_BANDS) band_last_us[bstate[core].band] = dt;
    uint32_t lines = (uint32_t)((float)dt / PSXV_LINE_US) + 1;
    if (path_hits(bstate[core].start_line, lines, bstate[core].y0, bstate[core].y1)) collisions++;
    bstate[core].band = -1;
}

/* The next band for this core (bands first..n-1 not taken yet, the scan
 * outside it for as long as it takes to draw), taken; -1 when none is left.
 * Both cores take from the same bands (engine/render/scrollrt.cpp). */
int __not_in_flash_func(dx_band_take)(int n, const int *y, const int *h, volatile uint8_t *taken, int top, int first) {
    band_done();
    const int core = (int)get_core_num();
    /* the claimable spin locks are only 8 (24..31), TinyUSB takes up to 5
     * and the console one: a ninth claim panicked at the first game frame
     * (Z0 and FN console builds: "No spinlocks are available"). The OS's
     * second lock, unused here (frank-sdk's heap has the first) */
    if (!band_lock) band_lock = spin_lock_init(PICO_SPINLOCK_ID_OS2);
    uint32_t t0 = time_us_32();
    /* the scan travel while a band is drawn: the time it took last frame
     * (the same rows, nearly the same content), with a margin; the slowest
     * band lately for one not drawn yet */
    uint32_t travel[MAX_BANDS];
    for (int i = first; i < n && i < MAX_BANDS; i++) {
        uint32_t us = band_last_us[i] ? band_last_us[i] : bstate[core].peak_us;
        travel[i] = (uint32_t)((float)us * 1.25f / PSXV_LINE_US) + 12;
    }
    for (;;) {
        if (core == 0) input_mid_frame();
        uint32_t l = beam();
        int pick = -1, last = -1;
        uint32_t irq = spin_lock_blocking(band_lock);
        for (int i = first; i < n && i < MAX_BANDS; i++) {
            if (taken[i]) continue;
            last = i;
            if (!path_hits(l, travel[i], top + y[i] - 2, top + y[i] + h[i] + 2)) {
                pick = i;
                break;
            }
        }
        /* none can be drawn in time: wait, unless it would never come (a
         * band longer than the frame) or for longer than a frame */
        if (pick < 0 && last >= 0 && (travel[last] + (uint32_t)h[last] >= PSXV_TOTAL_LINES || time_us_32() - t0 > 17000))
            pick = last;
        if (pick >= 0) taken[pick] = 1;
        spin_unlock(band_lock, irq);
        if (last < 0) {
            beam_wait_us += core == 0 ? time_us_32() - t0 : 0;
            return -1;
        }
        if (pick >= 0) {
            if (core == 0) beam_wait_us += time_us_32() - t0;
            bstate[core].band = pick;
            bstate[core].y0 = top + y[pick];
            bstate[core].y1 = bstate[core].y0 + h[pick];
            bstate[core].start_us = time_us_32();
            bstate[core].start_line = beam();
            return pick;
        }
    }
}

/* a lock for what both cores add to while drawing */
static spin_lock_t *draw_lock;
static uint32_t draw_lock_irq;
void __not_in_flash_func(dx_lock)(void) {
    /* a striped lock (shared with the SDK's short sections): held for a few
     * stores, interrupts masked (no claimable lock spent, dx_band_take) */
    if (!draw_lock) draw_lock = spin_lock_instance(next_striped_spin_lock_num()); /* (not init: an unlock of a shared lock) */
    uint32_t irq = spin_lock_blocking(draw_lock);
    draw_lock_irq = irq;
}
void __not_in_flash_func(dx_unlock)(void) { spin_unlock(draw_lock, draw_lock_irq); }

/* The next dungeon tile copied into SRAM by DMA while the current one is
 * drawn (engine/render/scrollrt.cpp): one sequential stream from PSRAM
 * (or flash) through the uncached window, instead of the CPU stalling on
 * each 8-byte cache line. Core 0 only. */
static int prefetch_ch = -1;
extern int dx_tile_prefetch; /* 1: DMA from the uncached window, 2: the XIP stream */
void __not_in_flash_func(dx_prefetch)(void *dst, const void *src, uint32_t words) {
    if (prefetch_ch < 0) prefetch_ch = dma_claim_unused_channel(true);
    uintptr_t a = (uintptr_t)src;
    dma_channel_config c = dma_channel_get_default_config((uint)prefetch_ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_write_increment(&c, true);
    if (dx_tile_prefetch == 2 && a >= 0x10000000u && a < 0x12000000u) {
        /* the stream: sequential bursts in the bus's idle time */
        xip_ctrl_hw->stream_ctr = 0;
        while (!(xip_ctrl_hw->stat & XIP_STAT_FIFO_EMPTY)) (void)xip_aux_hw->stream;
        xip_ctrl_hw->stream_addr = a;
        xip_ctrl_hw->stream_ctr = words;
        channel_config_set_read_increment(&c, false);
        channel_config_set_dreq(&c, DREQ_XIP_STREAM);
        dma_channel_configure((uint)prefetch_ch, &c, dst, (const void *)&xip_aux_hw->stream, words, true);
        return;
    }
    if (a >= 0x10000000u && a < 0x12000000u) a += 0x04000000u; /* the uncached alias */
    channel_config_set_read_increment(&c, true);
    dma_channel_configure((uint)prefetch_ch, &c, dst, (const void *)a, words, true);
}
void __not_in_flash_func(dx_prefetch_wait)(void) {
    if (prefetch_ch >= 0)
        while (dma_hw->ch[prefetch_ch].al1_ctrl & DMA_CH0_CTRL_TRIG_BUSY_BITS) tight_loop_contents();
}

/* the view in bands by both cores ("cores 1|2") */
int dx_band_cores(void) { return dual && dx_band_rows() > 0 ? 2 : 1; }

void dx_wait_beam_clear(int y, int h) {
    uint32_t t0 = time_us_32();
    /* the scan is a few lines ahead of what dx_video_scanline says (the
     * line buffers): keep a margin on both sides */
    for (;;) {
        uint32_t line = dx_video_scanline();
        if (line >= (uint32_t)DX_H || (int)line + 4 < y || (int)line > y + h + 4) break;
    }
    beam_wait_us += time_us_32() - t0;
}
/* The panel (rows y..y+h) drawn while the scan stays out of it: what is
 * drawn there in steps (the info box's background, then its text) is never
 * seen half done. Waits until the scan cannot reach the rows within the
 * time the panel takes (measured, plus a margin). */
static uint32_t panel_peak_us = 1000;
static uint32_t panel_start_us, panel_start_line;
static int panel_y0, panel_y1;
static uint32_t panel_collisions;

void dx_panel_begin(int y, int h) {
    if (dx_band_rows() <= 0) {
        panel_y1 = panel_y0 = 0;
        return;
    }
    band_done();
    uint32_t t0 = time_us_32();
    uint32_t travel = (uint32_t)((float)panel_peak_us * 1.1f / PSXV_LINE_US) + 6;
    if (travel + (uint32_t)h < PSXV_TOTAL_LINES)
        while (path_hits(beam(), travel, y - 2, y + h + 2) && time_us_32() - t0 < 17000) input_mid_frame();
    beam_wait_us += time_us_32() - t0;
    panel_y0 = y;
    panel_y1 = y + h;
    panel_start_us = time_us_32();
    panel_start_line = beam();
}

/* the panel can be drawn now, without waiting for the scan */
bool dx_panel_ready(int y, int h) {
    if (dx_band_rows() <= 0) return true;
    uint32_t travel = (uint32_t)((float)panel_peak_us * 1.1f / PSXV_LINE_US) + 6;
    return !path_hits(beam(), travel, y - 2, y + h + 2);
}

/* Quality in heavy scenes ("quality auto|0|1|2"): from the frame time, a
 * running average: above 30 ms (under 33 fps) fewer missile sprites are
 * drawn (level 1: one in 2, level 2: one in 3, engine/render/scrollrt.cpp),
 * back to full once the frames are short again. */
static int quality_fixed = -1; /* -1: auto */
static int quality_level;
static uint32_t frame_avg_us, quality_changed_us, quality_frames[3];

int dx_quality_level(void) { return quality_fixed >= 0 ? quality_fixed : quality_level; }

static void quality_update(uint32_t dt) {
    if (dt > 200000) return; /* a load, not a frame */
    frame_avg_us = frame_avg_us ? (frame_avg_us * 7 + dt) / 8 : dt;
    quality_frames[dx_quality_level()]++;
    uint32_t now = time_us_32();
    if (now - quality_changed_us < 300000) return;
    int q = quality_level;
    if (frame_avg_us > 36000 && q < 2) q++;
    else if (frame_avg_us > 30000 && q < 1) q = 1;
    else if (frame_avg_us < 22000 && q > 0) q--;
    else if (frame_avg_us < 18000 && q > 1) q = 1; /* level 2 halves the drawing (interlace): only back once clearly light */
    if (q != quality_level) {
        quality_level = q;
        quality_changed_us = now;
    }
}

void dx_panel_end(void) {
    if (panel_y1 <= panel_y0) return;
    uint32_t dt = time_us_32() - panel_start_us;
    panel_peak_us = dt > panel_peak_us ? dt : panel_peak_us - panel_peak_us / 32;
    if (panel_peak_us < 200) panel_peak_us = 200;
    if (path_hits(panel_start_line, (uint32_t)((float)dt / PSXV_LINE_US) + 1, panel_y0, panel_y1)) panel_collisions++;
    panel_y1 = panel_y0 = 0;
}

#ifndef DX_VSYNC_WAIT
#define DX_VSYNC_WAIT 1 /* the copied frames (menus) are not speed-critical */
#endif
#ifndef DX_BACK_UNCACHED
#define DX_BACK_UNCACHED 0
#endif
#define PSRAM_CACHED(p) ((void *)(((uintptr_t)(p) >= 0x15000000u && (uintptr_t)(p) < 0x15800000u) ? (uintptr_t)(p) - 0x04000000u : (uintptr_t)(p)))
#define PSRAM_UNCACHED(p) ((uint8_t *)((uintptr_t)(p) + (DX_BACK_UNCACHED ? 0x04000000u : 0))) /* 0x11.. -> 0x15.. */

/* the PSRAM back buffer (uncached alias) for the frames that are copied */
static uint8_t *back_buf;
static bool drawing_back; /* the frame being drawn is in back_buf */

/* in the dungeon / town the game draws straight into the scanned frame, in
 * bands (dx_band_rows); the menus and everything else draw into the back
 * buffer and are copied at the flip (dx_game.cpp says which) */
__attribute__((weak)) int dx_game_in_play(void) { return 0; }

static void set_vmode(int m);

uint8_t *plat_video_init(int w, int h) {
    if (w != DX_W || h != DX_H) return NULL;
    scr_w = w;
    scr_h = h;
    back_buf = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (back_buf && (uintptr_t)back_buf >= 0x11000000u && (uintptr_t)back_buf < 0x11800000u)
        back_buf = PSRAM_UNCACHED(back_buf);
    memset(dx_video_front(), 0, (size_t)w * (size_t)h);
    if (back_buf) memset(back_buf, 0, (size_t)w * (size_t)h);
    back = dx_video_front();
    drawing_back = false;
    if (vmode == VMODE_PSRAM) set_vmode(VMODE_PSRAM);
    return back;
}

/* "vmode psram|bands|direct"; the PSRAM front (300 KB) only while in use */
static void set_vmode(int m) {
    if (m == VMODE_PSRAM && !front_ps) {
        front_ps = (uint8_t *)malloc((size_t)scr_w * (size_t)scr_h);
        if (front_ps && ((uintptr_t)front_ps < 0x11000000u || (uintptr_t)front_ps >= 0x11800000u)) {
            free(front_ps);
            front_ps = NULL;
        }
        if (front_ps) front_ps = PSRAM_UNCACHED(front_ps);
    }
    if (m == VMODE_PSRAM && !front_ps) m = VMODE_BANDS; /* no PSRAM for it */
    dx_frame_begin();
    vmode = m;
    if (m == VMODE_PSRAM) {
        memcpy(front_ps, dx_video_front(), (size_t)scr_w * (size_t)scr_h);
        dx_video_set_cursor(NULL);
        dx_video_set_scanout(front_ps);
    } else {
        dx_video_set_scanout(NULL);
        if (front_ps) {
            dx_frame_begin();
            free(PSRAM_CACHED(front_ps));
            front_ps = NULL;
        }
    }
}

/* ---- the view drawn by both cores (engine/render/scrollrt.cpp) ---- */

int __not_in_flash_func(dx_core_num)(void) { return (int)get_core_num(); }

static void (*volatile core1_fn)(void *);
static void *volatile core1_arg;
static volatile bool core1_busy;
static volatile uint32_t core1_done_us;
static int split_rows = 160;          /* core 1's strip: adapted to balance the two */
static uint32_t dual_frames, core0_wait_us, core1_idle_us;

/* The sound mix on core 1, between its jobs: every 2 ms (the HDMI
 * interrupt wakes it every line). Not while the flash is written: the mix
 * runs from flash and reads PSRAM (dx_audio_hold, dx_fcache.c). */
static volatile bool audio_hold, audio_busy;
static uint32_t audio_last_us;

static bool __not_in_flash_func(core1_audio)(void) {
    if (audio_hold || !dx_audio_on_core1() || time_us_32() - audio_last_us < 2000) return false;
    audio_busy = true;
    __dmb();
    if (audio_hold) {
        audio_busy = false;
        return false;
    }
    audio_last_us = time_us_32();
    dx_audio_pump();
    __dmb();
    audio_busy = false;
    return true;
}

/* core 0, around flash writes: core 1 out of the mix, and kept out */
void __not_in_flash_func(dx_audio_hold)(bool hold) {
    audio_hold = hold;
    __dmb();
    if (hold)
        while (audio_busy) tight_loop_contents();
}

/* the mix's lock (src/aulib): no interrupts masked (core 1 scans out) */
static spin_lock_t *audio_lock;
void __not_in_flash_func(dx_audio_lock)(void) {
    if (!audio_lock) audio_lock = spin_lock_init(spin_lock_claim_unused(true));
    spin_lock_unsafe_blocking(audio_lock);
}
void __not_in_flash_func(dx_audio_unlock)(void) { spin_unlock_unsafe(audio_lock); }

void __not_in_flash_func(dx_core1_loop)(void) {
    for (;;) {
        while (!core1_fn)
            if (!core1_audio()) __wfe();
        void (*fn)(void *) = core1_fn;
        fn(core1_arg);
        core1_fn = NULL;
        core1_done_us = time_us_32();
        __dmb();
        core1_busy = false;
        __sev();
    }
}

int dx_render_split(void) {
    return dual && vmode == VMODE_PSRAM && dx_game_in_play() ? split_rows : 0;
}

void dx_core1_run(void (*fn)(void *), void *arg) {
    core1_arg = arg;
    core1_busy = true;
    __dmb();
    core1_fn = fn;
    __sev();
}

void dx_core1_wait(void) {
    uint32_t t0 = time_us_32();
    while (core1_busy) {
        input_mid_frame();
        if (core1_busy) __wfe();
    }
    uint32_t t1 = time_us_32();
    /* balance: whoever finished first gets more rows next time */
    if (t1 - t0 > 200) {
        core0_wait_us += t1 - t0;
        if (split_rows > 32) split_rows -= 4; /* core 1 was the slower */
    } else if ((int32_t)(t0 - core1_done_us) > 200) {
        core1_idle_us += t0 - core1_done_us;
        if (split_rows < 320) split_rows += 4; /* core 0 was the slower */
    }
    dual_frames++;
}

/* ---- the cursor over the scan-out (engine/render/scrollrt.cpp) ---- */

#define CURSOR_MAX_W 64
#define CURSOR_MAX_H 96 /* the biggest item, 2 x 3 cells, with its outline: 58 x 86 */
/* in SRAM: core 1 reads them in the HDMI interrupt */
static uint8_t cur_pix_buf[2][CURSOR_MAX_W * CURSOR_MAX_H], cur_mask_buf[2][CURSOR_MAX_W / 8 * CURSOR_MAX_H];
static uint8_t *const cur_pix[2] = {cur_pix_buf[0], cur_pix_buf[1]};
static uint8_t *const cur_mask[2] = {cur_mask_buf[0], cur_mask_buf[1]};
static uint8_t *cur_scratch;
static int cur_shown = 1; /* the buffer pair on screen; the other is drawn into */
static bool cursor_failed;
static dx_cursor_t cur_base;      /* as the game drew it, */
static int cur_base_mx, cur_base_my; /* with the mouse here */
static volatile bool ptr_busy;      /* the main loop is changing these or the mouse's: mouse_moved leaves them */

bool dx_cursor_overlay(void) { return vmode != VMODE_PSRAM && dx_game_in_play() && !cursor_failed; }

bool dx_cursor_buffers(int w, int h, uint8_t **pixels, uint8_t **scratch, uint8_t **mask) {
    if (w > CURSOR_MAX_W || h > CURSOR_MAX_H) return false;
    if (!cur_scratch) {
        cur_scratch = (uint8_t *)malloc(CURSOR_MAX_W * CURSOR_MAX_H);
        if (!cur_scratch) {
            printf("cursor overlay: no memory, the game draws the cursor (it flickers)\n");
            cursor_failed = true;
            return false;
        }
    }
    int b = cur_shown ^ 1;
    *pixels = cur_pix[b];
    *mask = cur_mask[b];
    *scratch = cur_scratch;
    return true;
}

static void pointer_sync(void);
void dx_cursor_show(const uint8_t *pixels, const uint8_t *mask, int x, int y, int w, int h) {
    if (!pixels) {
        dx_video_set_cursor(NULL);
        return;
    }
    dx_cursor_t c = {pixels, mask, (int16_t)x, (int16_t)y, (uint16_t)w, (uint16_t)h};
    ptr_busy = true;
    cur_base = c;
    /* where the mouse is now, not where it was when the frame began */
    int mx, my;
    FSDL_MouseNow(&mx, &my, &cur_base_mx, &cur_base_my);
    c.x = (int16_t)(x + mx - cur_base_mx);
    c.y = (int16_t)(y + my - cur_base_my);
    dx_video_set_cursor(&c);
    cur_shown ^= 1;
    __compiler_memory_barrier();
    ptr_busy = false;
    pointer_sync();
}

/* The pointer moved over the picture to where the mouse is, whatever the game
 * is doing: from the USB interrupt with each report (mouse_moved), and after
 * the main loop took the mouse. At once when the scan is not in its rows,
 * else from the next frame on (it would show torn). */
static int mouse_rx, mouse_ry; /* the mouse speed's fractions (poll_hid) */
static void mouse_scale(int *dx, int *dy, int *rx, int *ry) {
    /* the settings' mouse speed (tenths), the fractions kept */
    const int k = dx_settings_mouse();
    if (dx_settings_mouse_invert()) *dy = -*dy;
    *rx += *dx * k, *ry += *dy * k;
    *dx = *rx / 10, *dy = *ry / 10;
    *rx -= *dx * 10, *ry -= *dy * 10;
}
static void cursor_follow(void) {
    const dx_cursor_t *now = dx_video_cursor();
    if (!now || now->pixels != cur_base.pixels) return;
    /* from the mouse's place when the game drew it, not from what the game has
     * taken since: it takes the motions at the frame's start and draws the
     * pointer at its end, and the pointer went back a frame in between */
    int mx, my, sx, sy, dx, dy, rx = mouse_rx, ry = mouse_ry;
    FSDL_MouseNow(&mx, &my, &sx, &sy);
    frank_input_mouse_peek(&dx, &dy); /* not taken by the main loop yet */
    mouse_scale(&dx, &dy, &rx, &ry);
    mx += dx, my += dy;
    mx = mx < 0 ? 0 : mx >= scr_w ? scr_w - 1 : mx;
    my = my < 0 ? 0 : my >= scr_h ? scr_h - 1 : my;
    dx_cursor_t c = cur_base;
    c.x = (int16_t)(c.x + mx - cur_base_mx);
    c.y = (int16_t)(c.y + my - cur_base_my);
    const int top = c.y < now->y ? c.y : now->y, bottom = (c.y > now->y ? c.y : now->y) + c.h;
    const int line = (int)dx_video_beam();
    if (line < DX_H && line + 8 >= top && line <= bottom + 4)
        dx_video_set_cursor_vsync(&c);
    else if (c.x != now->x || c.y != now->y)
        dx_video_set_cursor(&c);
}
static void pointer_sync(void) { /* the main loop's */
    const uint32_t irq = save_and_disable_interrupts();
    cursor_follow();
    restore_interrupts(irq);
}
static uint32_t ptr_moves;
static void mouse_moved(void) { /* the USB interrupt, core 0 */
    if (ptr_busy) return; /* the main loop does it in a moment */
    ptr_moves++;
    cursor_follow();
}

/* The flicker check ("flick on|off"): every row the scan showed since the
 * last flip must be that row of the last frame or of this one; anything
 * else was a frame half drawn (flicker). Counted per 32-row bucket. */
static uint32_t flk_prev[DX_H] __attribute__((section(".psram_bss"))); /* SRAM is short */
static bool flk_have_prev;
static uint32_t flk_frames, flk_bad_frames, flk_bad_rows, flk_bucket[DX_H / 32];
static uint16_t flk_rows[8]; /* the first rows caught, for the report */
static int flk_nrows;

static void flicker_check(void) {
    const bool on = dx_flk_on && vmode != VMODE_PSRAM && dx_game_in_play();
    if (!on) {
        flk_have_prev = false;
        return;
    }
    const uint8_t *fb = dx_video_front();
    uint32_t bad = 0;
    for (int r = 0; r < DX_H; r++) {
        uint32_t f = dx_video_row_hash(fb + r * DX_W);
        uint32_t n = dx_flk_n[r];
        if (n > DX_FLK_SCANS) n = DX_FLK_SCANS;
        if (flk_have_prev) {
            for (uint32_t j = 0; j < n; j++) {
                uint32_t sh = dx_flk_scan[r][j];
                if (sh != f && sh != flk_prev[r]) {
                    bad++;
                    flk_bucket[r / 32]++;
                    int k = 0;
                    while (k < flk_nrows && flk_rows[k] != r) k++;
                    if (k == flk_nrows && flk_nrows < 8) flk_rows[flk_nrows++] = (uint16_t)r;
                    break;
                }
            }
        }
        dx_flk_n[r] = 0;
        flk_prev[r] = f;
    }
    if (flk_have_prev) {
        flk_frames++;
        if (bad) flk_bad_frames++;
        flk_bad_rows += bad;
    }
    flk_have_prev = true;
}

static void flicker_report(void) {
    printf("FLICK %lu of %lu frames had rows shown half drawn (%lu rows); by 32-row band:",
           (unsigned long)flk_bad_frames, (unsigned long)flk_frames, (unsigned long)flk_bad_rows);
    for (int i = 0; i < DX_H / 32; i++) printf(" %lu", (unsigned long)flk_bucket[i]);
    if (flk_nrows) {
        printf("; rows");
        for (int i = 0; i < flk_nrows; i++) printf(" %u", flk_rows[i]);
    }
    printf("\n");
    flk_nrows = 0;
    flk_frames = flk_bad_frames = flk_bad_rows = 0;
    memset(flk_bucket, 0, sizeof(flk_bucket));
}

/* time spent in the last flips, for "perf" */
volatile uint32_t dx_flip_us;

uint8_t *plat_video_flip(void) {
    band_done();
    flicker_check();
    uint32_t t0 = time_us_32();
    if (vmode == VMODE_PSRAM) {
        /* the finished frame to the front: the game goes on drawing into
         * the SRAM frame (5 ms of uncached PSRAM writes) */
        if (back != dx_video_front()) {
            /* coming from a direct mode's menu back buffer */
            if (drawing_back) memcpy(dx_video_front(), back_buf, (size_t)scr_w * (size_t)scr_h);
            back = dx_video_front();
            drawing_back = false;
        }
        /* by DMA, while the game runs its logic; DrawAndBlit waits for it
         * (dx_frame_begin) before it draws */
        dx_frame_begin();
        copy_to_front();
        /* the menus and the load screens draw again right after the flip,
         * not from DrawAndBlit: no overlap there */
        if (!dx_game_in_play()) dx_frame_begin();
        goto done;
    }
    if (drawing_back) {
#if DX_VSYNC_WAIT
        /* tear-free: from the start of the vertical blank the copy (5 ms)
         * outruns the scan (16.7 ms) */
        while (dx_video_scanline() < (uint32_t)DX_H - 8) tight_loop_contents();
#endif
        memcpy(dx_video_front(), back_buf, (size_t)scr_w * (size_t)scr_h);
    }
    const bool direct = dx_game_in_play();
    if (!direct) dx_video_set_cursor(NULL); /* the menus draw their own */
    /* the back buffer is only needed outside the dungeon: its 300 KB of
     * PSRAM go back to the heap meanwhile (level 16 needs every byte) */
    if (direct && back_buf) {
        free(PSRAM_CACHED(back_buf));
        back_buf = NULL;
    } else if (!direct && !back_buf) {
        back_buf = (uint8_t *)malloc((size_t)scr_w * (size_t)scr_h);
        if (back_buf && (uintptr_t)back_buf >= 0x11000000u && (uintptr_t)back_buf < 0x11800000u)
            back_buf = PSRAM_UNCACHED(back_buf);
        /* no memory: the menus are drawn straight to the screen (flicker) */
    }
    drawing_back = !direct && back_buf != NULL;
    back = drawing_back ? back_buf : dx_video_front();
done:
    dx_flip_us = time_us_32() - t0;
    {
        static uint32_t last;
        uint32_t now = time_us_32();
        if (last) {
            uint32_t dt = now - last;
            perf_frame_us += dt;
            if (dx_game_in_play()) quality_update(dt);
            if (dt > perf_worst_us) perf_worst_us = dt;
            if (dt > 400000 && dx_game_in_play()) printf("STALL %lu ms\n", (unsigned long)(dt / 1000)); /* a frame held up */
            perf_flip_us += dx_flip_us;
            perf_frames++;
        }
        last = now;
    }
    dx_harness_frame(0);
    platform_watchdog_feed();
    frank_crumb_tick();   /* a frame: the stall watcher (frank-sdk recovery.c) records where a hang stands */
    static uint32_t frames;
    if (++frames == 120) { /* two seconds of frames: a good boot, its clocks good */
        platform_boot_ok();
        dx_settings_boot_ok();
    }
    return back;
}

void plat_video_set_palette(const uint8_t *colors, int first, int n) {
    for (int i = 0; i < n && first + i < 256; i++) memcpy(pal_rgba[first + i], colors + 4 * i, 4);
    dx_video_set_palette(&pal_rgba[0][0], 4);
}

/* the screen over the console as a binary PPM (tools/console.py shot) */
int dx_save_ppm(const char *path) {
    (void)path;
#if DX_CONSOLE_USB
    extern int cdc_xfer_send_frame(const uint8_t *fb, const uint8_t (*pal)[4], int w, int h);
    return cdc_xfer_send_frame(dx_video_front(), (const uint8_t(*)[4])pal_rgba, scr_w, scr_h);
#else
    return -1;
#endif
}

/* ---- input --------------------------------------------------------- */


static void perf_report(void) {
    if (!perf_frames) {
        printf("PERF no frames\n");
        return;
    }
    extern void dx_heap_report(void);
    printf("PERF copy waits %lu us/frame; two cores %s: split at row %d, core 0 waited %lu us, core 1 idle %lu us a frame\n",
           (unsigned long)(copy_wait_us / perf_frames), dual ? "on" : "off", split_rows,
           (unsigned long)(dual_frames ? core0_wait_us / dual_frames : 0),
           (unsigned long)(dual_frames ? core1_idle_us / dual_frames : 0));
    copy_wait_us = 0;
    core0_wait_us = core1_idle_us = 0;
    dual_frames = 0;
    {
        extern uint32_t dx_stat_tile_ops, dx_stat_tile_bytes, dx_stat_tiles_distinct, dx_stat_sprite_ops;
        const uint32_t f = perf_frames ? perf_frames : 1;
        printf("PERF tiles %lu a frame (%lu distinct), %lu KB streamed a frame; sprites streamed %lu a frame\n",
               (unsigned long)(dx_stat_tile_ops / f), (unsigned long)(dx_stat_tiles_distinct / f),
               (unsigned long)(dx_stat_tile_bytes / f / 1024), (unsigned long)(dx_stat_sprite_ops / f));
        extern uint32_t dx_stat_cache_hits, dx_stat_cache_saved, dx_stat_cache_tiles;
        printf("PERF tile cache %lu tiles a frame, %lu hits, %lu KB not streamed a frame\n",
               (unsigned long)(dx_stat_cache_tiles / f), (unsigned long)(dx_stat_cache_hits / f),
               (unsigned long)(dx_stat_cache_saved / f / 1024));
        dx_stat_cache_hits = dx_stat_cache_saved = dx_stat_cache_tiles = 0;
        dx_stat_tile_ops = dx_stat_tile_bytes = dx_stat_tiles_distinct = dx_stat_sprite_ops = 0;
    }
    printf("PERF vmode %d, bands %d, beam waits %lu us/frame, band %lu us, collisions %lu (%lu%% of frames)\n", vmode, band_rows,
           (unsigned long)(beam_wait_us / perf_frames), (unsigned long)band_us, (unsigned long)collisions,
           (unsigned long)(collisions * 100 / perf_frames));
    beam_wait_us = 0;
    printf("PERF panel %lu us (peak), collisions %lu; quality %s, frames at 0/1/2: %lu %lu %lu\n", (unsigned long)panel_peak_us,
           (unsigned long)panel_collisions, quality_fixed < 0 ? "auto" : "fixed", (unsigned long)quality_frames[0],
           (unsigned long)quality_frames[1], (unsigned long)quality_frames[2]);
    quality_frames[0] = quality_frames[1] = quality_frames[2] = 0;
    printf("PERF per frame:");
    for (int i = 0; i < 3; i++) {
        printf(" %s %lu us", phase_name[i], (unsigned long)(perf_frames ? phase_us[i] / perf_frames : 0));
        phase_us[i] = 0;
    }
    printf("\n");
    collisions = 0;
    panel_collisions = 0;
    printf("PERF %lu frames: %lu us/frame (%lu.%lu fps), flip %lu us, worst %lu us\n", (unsigned long)perf_frames,
           (unsigned long)(perf_frame_us / perf_frames), (unsigned long)(1000000ull * perf_frames / perf_frame_us),
           (unsigned long)(10000000ull * perf_frames / perf_frame_us % 10), (unsigned long)(perf_flip_us / perf_frames),
           (unsigned long)perf_worst_us);
    dx_heap_report();
    perf_frames = 0;
    perf_frame_us = perf_flip_us = 0;
    perf_worst_us = 0;
}

/* the bench's write watch ("watch ADDR"): core 0's DWT comparators 0 and 1
 * on writes to the word at ADDR and to SCRATCH_X's first word (the HSTX
 * line IRQ's code; past the main stack's top). The first hit's writer is
 * recorded here, kept across the reboot that follows a corruption, and the
 * watch is taken off; "watch" prints it. */
#include "hardware/structs/m33.h"
static volatile uint32_t __attribute__((section(".uninitialized_data"))) dx_watch[32];
#define DX_WATCH_MAGIC 0x57A7C400u
void __attribute__((used)) dx_watch_hit(const uint32_t *frame) {
    if (dx_watch[0] != DX_WATCH_MAGIC) {
        dx_watch[1] = frame[6];   /* the PC (the instruction after the write) */
        dx_watch[2] = frame[5];   /* the LR */
        dx_watch[3] = (m33_hw->dwt_function0 >> 24 & 1) | (m33_hw->dwt_function1 >> 24 & 1) << 1;
        dx_watch[4] = (uint32_t)(uintptr_t)frame;
        for (int i = 0; i < 24; i++) dx_watch[8 + i] = frame[8 + i];   /* the caller's stack: return addresses */
        dx_watch[0] = DX_WATCH_MAGIC;
    }
    m33_hw->dwt_function0 = 0;
    m33_hw->dwt_function1 = 0;
}
void __attribute__((naked)) isr_debugmonitor(void) {
    __asm volatile(
        "tst lr, #4\n"
        "ite eq\n"
        "mrseq r0, msp\n"
        "mrsne r0, psp\n"
        "push {r4, lr}\n"
        "bl dx_watch_hit\n"
        "pop {r4, pc}\n");
}
static void watch_arm(uint32_t addr) {
    *(volatile uint32_t *)0xE000EE04u = 0xFu;   /* DAUTHCTRL: Secure self-hosted debug allowed */
    m33_hw->demcr |= M33_DEMCR_TRCENA_BITS | M33_DEMCR_MON_EN_BITS;
    m33_hw->shpr[2] &= ~0xFFu;                  /* DebugMonitor at the top priority */
    dx_watch[0] = 0;
    /* MATCH 0b0101: a data address, writes; ACTION 0b01: a debug event; DATAVSIZE 2: the word */
    const uint32_t fn = 0x5u | 1u << 4 | 2u << 10;
    m33_hw->dwt_comp0 = addr & ~3u;
    m33_hw->dwt_function0 = fn;
    m33_hw->dwt_comp1 = 0x20080000u;
    m33_hw->dwt_function1 = fn;
    __dsb();
    __isb();
}
/* a range, LO..HI: comparator 0 its base (writes), comparator 1 its limit */
static void watch_arm_range(uint32_t lo, uint32_t hi) {
    watch_arm(lo);
    m33_hw->dwt_function0 = 0;
    m33_hw->dwt_function1 = 0;
    m33_hw->dwt_comp0 = lo;
    m33_hw->dwt_comp1 = hi;
    m33_hw->dwt_function1 = 0x7u;               /* MATCH 0b0111: the data address limit of comparator 0's */
    m33_hw->dwt_function0 = 0x5u | 1u << 4;     /* writes, a debug event; DATAVSIZE 0 (a range) */
    __dsb();
    __isb();
}
static void watch_report(void) {
    printf("WATCH regs: DEMCR=%08lx DAUTHCTRL=%08lx DHCSR=%08lx DWT_CTRL=%08lx FUNC0=%08lx COMP0=%08lx\n",
           (unsigned long)m33_hw->demcr, (unsigned long)*(volatile uint32_t *)0xE000EE04u,
           (unsigned long)*(volatile uint32_t *)0xE000EDF0u, (unsigned long)m33_hw->dwt_ctrl,
           (unsigned long)m33_hw->dwt_function0, (unsigned long)m33_hw->dwt_comp0);
    if (dx_watch[0] != DX_WATCH_MAGIC) {
        printf("WATCH no hit recorded\n");
        return;
    }
    printf("WATCH hit (comparators %lu): PC=%08lx LR=%08lx SP=%08lx\n", (unsigned long)dx_watch[3],
           (unsigned long)dx_watch[1], (unsigned long)dx_watch[2], (unsigned long)dx_watch[4]);
    printf("WATCH stack:");
    for (int i = 0; i < 24; i++) printf(" %08lx", (unsigned long)dx_watch[8 + i]);
    printf("\n");
}

static bool mid_on;
static uint32_t mid_polls, mid_gap_max;
static void on_cmd(const char *line) {
#if DX_CONSOLE_USB
    if (cdc_xfer_command(line)) return;
#endif
    int secs;
    if (sscanf(line, "prof %d", &secs) == 1) {
        extern void dx_prof_start(int seconds);
        dx_prof_start(secs);
        return;
    }
    if (sscanf(line, "bands %d", &secs) == 1) {
        band_rows = secs > 0 ? secs : DX_BAND_ROWS;
        set_vmode(secs < 0 ? VMODE_DIRECT : VMODE_BANDS);
        printf("OK bands %d\n", band_rows);
        return;
    }
    if (sscanf(line, "cores %d", &secs) == 1) {
        dual = secs >= 2;
        printf("OK cores %d\n", dual ? 2 : 1);
        return;
    }
    if (!strncmp(line, "watch", 5)) {
        unsigned addr, hi;
        if (!strcmp(line, "watch touch")) {   /* a write the watch must catch: the word rewritten as it is */
            volatile uint32_t *w = (volatile uint32_t *)0x20080000u;
            *w = *w;
            watch_report();
        } else if (sscanf(line, "watch range %x %x", &addr, &hi) == 2) {
            watch_arm_range(addr, hi);
            printf("OK watch %08x..%08x (core 0 writes)\n", addr, hi);
        } else if (sscanf(line, "watch %x", &addr) == 1) {
            watch_arm(addr);
            printf("OK watch %08x and 20080000 (core 0 writes)\n", addr);
        } else {
            watch_report();
        }
        return;
    }
    if (!strcmp(line, "wd")) {
        printf("WD %lu ms left\n", (unsigned long)watchdog_get_time_remaining_ms());
        return;
    }
    if (!strncmp(line, "heap", 4)) { /* "heap mark|diff|all": big PSRAM blocks by caller */
        extern void dx_heap_trace_cmd(const char *arg);
        dx_heap_trace_cmd(line[4] ? line + 5 : "all");
        return;
    }
    if (!strcmp(line, "stackfault")) { /* the main stack run out on purpose: the guard (dx_board_main.c) */
        extern int dx_stack_eat(int n);
        printf("STACK eating: %d\n", dx_stack_eat(1 << 20));
        return;
    }
    if (!strcmp(line, "stack")) {
        extern void dx_core1_stack_report(void);
        dx_core1_stack_report();
        return;
    }
    if (!strncmp(line, "mixcore", 7)) {
        int c = 1;
        sscanf(line, "mixcore %d", &c);
        dx_audio_hold(true); /* core 1 out of the mix first */
        dx_audio_use_core1(c == 1);
        dx_audio_hold(false);
        printf("OK mixcore %d\n", c == 1 ? 1 : 0);
        return;
    }
    if (!strncmp(line, "interlace", 9)) {
        dx_band_interlace = strstr(line, "off") == NULL;
        printf("OK interlace %d\n", dx_band_interlace);
        return;
    }
    if (!strncmp(line, "replay", 6)) {
        dx_view_replay = strstr(line, "off") == NULL;
        printf("OK replay %d\n", dx_view_replay);
        return;
    }
    if (!strncmp(line, "tcache", 6)) {
        extern int dx_tile_cache;
        dx_tile_cache = strstr(line, "off") == NULL;
        printf("OK tcache %s\n", dx_tile_cache ? "on" : "off");
        return;
    }
    if (!strncmp(line, "sprefetch", 9)) {
        dx_sprite_prefetch = strstr(line, "off") == NULL;
        printf("OK sprefetch %s\n", dx_sprite_prefetch ? "on" : "off");
        return;
    }
    if (!strncmp(line, "prefetch", 8)) {
        int m;
        dx_tile_prefetch = sscanf(line, "prefetch %d", &m) == 1 ? m : strstr(line, "off") == NULL;
        printf("OK prefetch %d\n", dx_tile_prefetch);
        return;
    }
    if (!strncmp(line, "quality", 7)) {
        int q;
        quality_fixed = sscanf(line, "quality %d", &q) == 1 ? (q < 0 ? 0 : q > 2 ? 2 : q) : -1;
        printf("OK quality %s\n", quality_fixed < 0 ? "auto" : quality_fixed == 0 ? "0" : quality_fixed == 1 ? "1" : "2");
        return;
    }
    if (!strncmp(line, "ramcopy", 7)) {
        dx_assets_in_ram = strstr(line, "off") == NULL;
        printf("OK ramcopy %s (from the next level load)\n", dx_assets_in_ram ? "on" : "off");
        return;
    }
    if (!strncmp(line, "flick", 5)) {
        dx_flk_on = strstr(line, "off") == NULL;
        flk_frames = flk_bad_frames = flk_bad_rows = 0;
        memset(flk_bucket, 0, sizeof(flk_bucket));
        printf("OK flick %s\n", dx_flk_on ? "on" : "off");
        return;
    }
    if (!strncmp(line, "midpoll", 7)) {
        if (line[7]) {
            mid_on = strstr(line, "on") != NULL;
            frank_input_mouse_fast(mid_on, mouse_moved);
        }
        printf("pointer moved %lu times in the USB interrupt\n", (unsigned long)ptr_moves);
        static uint32_t n0, t0;
        const uint32_t t = time_us_32();
        printf("midpoll %s, %lu polls, one every %lu us since the last ask, %lu us at most\n", mid_on ? "on" : "off",
               (unsigned long)mid_polls, (unsigned long)((t - t0) / (mid_polls - n0 ? mid_polls - n0 : 1)),
               (unsigned long)mid_gap_max);
        n0 = mid_polls, t0 = t, mid_gap_max = 0;
        return;
    }
    if (!strncmp(line, "vmode", 5)) {
        if (strstr(line, "psram")) set_vmode(VMODE_PSRAM);
        else if (strstr(line, "bands")) set_vmode(VMODE_BANDS);
        else if (strstr(line, "direct")) set_vmode(VMODE_DIRECT);
        printf("OK vmode %s\n", vmode == VMODE_PSRAM ? "psram" : vmode == VMODE_BANDS ? "bands" : "direct");
        return;
    }
    if (!strcmp(line, "dvi")) { /* the bench: as DEL held at power-on */
        frank_video_force_dvi();
        printf("OK dvi\n");
        return;
    }
    if (!strcmp(line, "hang")) {
        dx_settings_hang();
        return;
    }
    if (!strncmp(line, "output ", 7)) { /* "output hdmi|i2s": the sound's output (the setting, unsaved) */
        dx_audio_set_output(strstr(line, "hdmi") ? DX_AUDIO_OUT_HDMI : DX_AUDIO_OUT_I2S);
        printf("OK output %s\n", dx_audio_output() == DX_AUDIO_OUT_HDMI ? "hdmi" : "i2s");
        return;
    }
    if (sscanf(line, "tone %d", &secs) == 1) {
        extern void dx_audio_tone(int hz);
        dx_audio_tone(secs);
        printf("OK tone %d\n", secs);
        return;
    }
    if (!strcmp(line, "audio")) {
        extern void dx_audio_report(void);
        dx_audio_report();
        return;
    }
    if (!strcmp(line, "perf")) {
        perf_report();
        if (dx_flk_on) flicker_report();
        return;
    }
    dx_harness_command(line);
}

/* "prof SECONDS" is the port's own profiler (dx_prof.c), not frank-sdk's
 * built-in of that name: a firmware's command takes a built-in's place */
static void cmd_prof(const char *args) {
    char line[32];
    snprintf(line, sizeof(line), "prof %s", args);
    on_cmd(line);
}

void dx_console_init(void) {
    frank_console_add("prof", cmd_prof, "SECONDS: sample core 0's PC (tools/prof.py)");
}

/* HID usage -> SDL 1.2 key, and the character it types unshifted/shifted */
static SDLKey hid_key(uint8_t u) {
    if (u >= 0x04 && u <= 0x1d) return (SDLKey)(SDLK_a + (u - 0x04));
    if (u >= 0x1e && u <= 0x26) return (SDLKey)(SDLK_1 + (u - 0x1e));
    if (u == 0x27) return SDLK_0;
    if (u >= 0x3a && u <= 0x45) return (SDLKey)(SDLK_F1 + (u - 0x3a));
    switch (u) {
    case 0x28: return SDLK_RETURN;
    case 0x29: return SDLK_ESCAPE;
    case 0x2a: return SDLK_BACKSPACE;
    case 0x2b: return SDLK_TAB;
    case 0x2c: return SDLK_SPACE;
    case 0x2d: return SDLK_MINUS;
    case 0x2e: return SDLK_EQUALS;
    case 0x2f: return SDLK_LEFTBRACKET;
    case 0x30: return SDLK_RIGHTBRACKET;
    case 0x31: return SDLK_BACKSLASH;
    case 0x33: return SDLK_SEMICOLON;
    case 0x34: return SDLK_QUOTE;
    case 0x35: return SDLK_BACKQUOTE;
    case 0x36: return SDLK_COMMA;
    case 0x37: return SDLK_PERIOD;
    case 0x38: return SDLK_SLASH;
    case 0x39: return SDLK_CAPSLOCK;
    case 0x46: return SDLK_PRINT;
    case 0x47: return SDLK_SCROLLOCK;
    case 0x48: return SDLK_PAUSE;
    case 0x49: return SDLK_INSERT;
    case 0x4a: return SDLK_HOME;
    case 0x4b: return SDLK_PAGEUP;
    case 0x4c: return SDLK_DELETE;
    case 0x4d: return SDLK_END;
    case 0x4e: return SDLK_PAGEDOWN;
    case 0x4f: return SDLK_RIGHT;
    case 0x50: return SDLK_LEFT;
    case 0x51: return SDLK_DOWN;
    case 0x52: return SDLK_UP;
    case 0x53: return SDLK_NUMLOCK;
    case 0x54: return SDLK_KP_DIVIDE;
    case 0x55: return SDLK_KP_MULTIPLY;
    case 0x56: return SDLK_KP_MINUS;
    case 0x57: return SDLK_KP_PLUS;
    case 0x58: return SDLK_KP_ENTER;
    case 0x59: return SDLK_KP1;
    case 0x5a: return SDLK_KP2;
    case 0x5b: return SDLK_KP3;
    case 0x5c: return SDLK_KP4;
    case 0x5d: return SDLK_KP5;
    case 0x5e: return SDLK_KP6;
    case 0x5f: return SDLK_KP7;
    case 0x60: return SDLK_KP8;
    case 0x61: return SDLK_KP9;
    case 0x62: return SDLK_KP0;
    case 0x63: return SDLK_KP_PERIOD;
    case 0xe0: return SDLK_LCTRL;
    case 0xe1: return SDLK_LSHIFT;
    case 0xe2: return SDLK_LALT;
    case 0xe3: return SDLK_LSUPER;
    case 0xe4: return SDLK_RCTRL;
    case 0xe5: return SDLK_RSHIFT;
    case 0xe6: return SDLK_RALT;
    case 0xe7: return SDLK_RSUPER;
    default: return SDLK_UNKNOWN;
    }
}

static Uint16 key_char(SDLKey k, int shift) {
    static const char shifted_digits[] = ")!@#$%^&*(";
    if (k >= SDLK_a && k <= SDLK_z) return (Uint16)(shift ? k - 32 : k);
    if (k >= SDLK_0 && k <= SDLK_9) return (Uint16)(shift ? shifted_digits[k - SDLK_0] : k);
    if (k == SDLK_SPACE) return ' ';
    if (k < 128 && k >= 32) {
        if (!shift) return (Uint16)k;
        switch (k) {
        case SDLK_MINUS: return '_';
        case SDLK_EQUALS: return '+';
        case SDLK_LEFTBRACKET: return '{';
        case SDLK_RIGHTBRACKET: return '}';
        case SDLK_BACKSLASH: return '|';
        case SDLK_SEMICOLON: return ':';
        case SDLK_QUOTE: return '"';
        case SDLK_BACKQUOTE: return '~';
        case SDLK_COMMA: return '<';
        case SDLK_PERIOD: return '>';
        case SDLK_SLASH: return '?';
        default: return (Uint16)k;
        }
    }
    if (k == SDLK_RETURN || k == SDLK_KP_ENTER) return '\r';
    if (k == SDLK_BACKSPACE) return 8;
    if (k == SDLK_ESCAPE) return 27;
    if (k == SDLK_TAB) return 9;
    return 0;
}

/* frank-sdk's input: the USB host (USB_HID builds) and the M2's PS/2 ports,
 * keys as HID usages */
static void poll_hid(void) {
    platform_usb_poll();
    frank_key_t ev;
    while (frank_input_key(&ev)) {
        SDLKey k = hid_key(ev.key);
        if (k == SDLK_UNKNOWN) continue;
        int shift = (SDL_GetModState() & KMOD_SHIFT) != 0;
        FSDL_KeyEvent(k, ev.down, ev.down ? key_char(k, shift) : 0);
    }
    int dx, dy, wheel;
    uint8_t mb;
    ptr_busy = true;
    __compiler_memory_barrier();
    frank_input_mouse(&dx, &dy, &wheel, &mb);
    mouse_scale(&dx, &dy, &mouse_rx, &mouse_ry);
    if (dx || dy) FSDL_MouseMotionRel(dx, dy);
    __compiler_memory_barrier();
    ptr_busy = false;
    pointer_sync();
    static uint8_t buttons;
    static const int map[3] = {SDL_BUTTON_LEFT, SDL_BUTTON_RIGHT, SDL_BUTTON_MIDDLE};
    for (int b = 0; b < 3; b++) {
        int now = (mb >> b) & 1, was = (buttons >> b) & 1;
        if (now != was) FSDL_MouseButton(map[b], now);
    }
    buttons = mb;
    if (wheel > 0) {
        FSDL_MouseButton(SDL_BUTTON_WHEELUP, 1);
        FSDL_MouseButton(SDL_BUTTON_WHEELUP, 0);
    } else if (wheel < 0) {
        FSDL_MouseButton(SDL_BUTTON_WHEELDOWN, 1);
        FSDL_MouseButton(SDL_BUTTON_WHEELDOWN, 0);
    }
}

/* The USB host was polled once a frame, and a mouse's next report is asked for
 * only when the last was taken: one report a frame, a frame old, and the
 * pointer moved at the frame's end ("jelly"). Polled every ms while the frame
 * is drawn, and the pointer moved at once. What comes is queued for the game.
 * "midpoll on|off": the two compared. */
static bool mid_on = true;
static uint32_t mid_polls, mid_gap_max; /* the longest time between two */
static void input_mid_frame(void) {
    static uint32_t last;
    const uint32_t now = time_us_32();
    if (!mid_on || now - last < 1000) return;
    if (last && now - last > mid_gap_max) mid_gap_max = now - last;
    last = now;
    mid_polls++;
    poll_hid();
}

void dx_pointer_init(void) { frank_input_mouse_fast(true, mouse_moved); }

void plat_pump_events(void) {
    uint32_t ta = time_us_32();
    dx_audio_service();
    dx_phase_add(2, time_us_32() - ta);
    extern void dx_prof_poll(void);
    dx_prof_poll();
    platform_watchdog_feed();
    platform_console_poll(NULL, on_cmd);
    poll_hid();
    dx_harness_poll();
}
