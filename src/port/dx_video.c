/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Video (from frank-quake2's q2_video.c): one 640x480 8-bit frame in SRAM,
 * shown 1:1 at 640x480@60. There is no scanout loop: the line callback, in
 * the HSTX DMA IRQ on core 1, turns the next row into a BGR555 line through
 * the palette (640 lookups) into one of a few line buffers. Palette changes
 * are latched at vsync. Everything the IRQ touches is in SRAM: the HSTX
 * path must never wait on flash or PSRAM.
 *
 * PIO HDMI (DX_VIDEO_PIO: Z0, DV, or -DFRANK_HDMI_BACKEND=pio): frank-sdk's
 * hdmi_pio in its 640x480 mode, in the same IRQ on core 1, takes the 8-bit
 * row itself and turns it into its TMDS symbols through the palette (each
 * channel at the nearest DC-balanced level: close to the colour, not
 * exact). The row callback gives the frame's row as it is, or a copy with
 * the cursor on it. The mode's symbol buffers (27 KB) are lent from here.
 */

#include "dx_video.h"

#include "hardware/dma.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#if DX_VIDEO_PIO
#include <stddef.h>
#include "hdmi_pio.h"
#else
#include "psx_video.h"
#endif

static uint8_t fb[DX_W * DX_H] __attribute__((aligned(4)));
#if DX_VIDEO_PIO
/* the row handed out when it is not the frame's own (the cursor on it, the
 * PSRAM front, the flicker check): the driver expands it in the same call */
static uint32_t row_buf[DX_W / 4];
/* hdmi_pio's 640x480 mode: a line's symbols, four lines ahead, and the
 * palette's (sizeof(hires_full_t) + 15 alignment: 27159 bytes) */
#define HIRES_BYTES 27168
static uint8_t hires_mem[HIRES_BYTES] __attribute__((aligned(16)));
void *frank_video_hires_memory(size_t n) { return n <= sizeof(hires_mem) ? hires_mem : NULL; }
static volatile uint32_t vsync_us; /* when the vsync callback ran: the beam's clock */
#else
#define NSLOT 4 /* line buffers: the DMA reads a slot up to two lines after the callback */
/* the palettes and the staging lines in SCRATCH_X, a bank of its own: the
 * main SRAM is the frame's (SCRATCH_Y: the sound's rings) */
static uint16_t pal[2][256] __attribute__((aligned(4), section(".scratch_x.dx_pal")));
/* a third, in the main SRAM (SCRATCH_X is full): a palette set while
 * another waits for its vsync takes the free one, instead of the game
 * waiting up to a frame for that vsync (the caves' and Hell's colour cycling
 * sets one every frame: 3% of a heavy fight's frame went to that wait) */
static uint16_t pal3[256] __attribute__((aligned(4)));
/* (not const: in SRAM; .rodata is flash, which the line IRQ must never read:
 * during a flash write it faulted there) */
static uint16_t *pals[3] __attribute__((section(".data.dx_pals"))) = {pal[0], pal[1], pal3};
static uint32_t line_buf[NSLOT][DX_W / 2];
#endif

/* the cursor, overlaid at scan-out (dx_video_set_cursor): never missing
 * from a frame, whatever the game is drawing meanwhile */
static dx_cursor_t cursor_slot[8]; /* (moved up to once a ms: none is written again while a line reads it) */
static dx_cursor_t *volatile cursor_cur;
static int cursor_next;
static dx_cursor_t *volatile cursor_wait;  /* shown at the next vsync, */
static dx_cursor_t *volatile cursor_wait_for; /* if this is still the one shown */

static volatile int pal_front;
static volatile int pal_pending = -1;
static volatile uint32_t cur_line;

volatile uint32_t dx_vsync_count;

static void __not_in_flash_func(on_vsync)(void) {
#if DX_VIDEO_PIO
    vsync_us = time_us_32();
#endif
    int pending = pal_pending;
    if (pending >= 0) {
        pal_front = pending;
        /* cleared only if still that one: a newer one set meanwhile waits for the next vsync */
        __atomic_compare_exchange_n((int *)&pal_pending, &pending, -1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    dx_cursor_t *w = __atomic_exchange_n(&cursor_wait, NULL, __ATOMIC_SEQ_CST);
    if (w) {
        dx_cursor_t *was = cursor_wait_for;
        __atomic_compare_exchange_n(&cursor_cur, &was, w, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    dx_vsync_count++;
}

/* The picture scanned out: the SRAM frame, or a front buffer in PSRAM
 * (dx_video_set_scanout) the finished frames are copied to, so a frame is
 * never seen half drawn. PSRAM cannot be read while the flash is written
 * (they share the QSPI bus): dx_video_hold_psram() makes the scan-out use
 * the SRAM frame meanwhile, core 1 acknowledging from its next line on. */
static const uint8_t *volatile scanout;
static volatile uint32_t hold_req, hold_ack;

/* The PSRAM rows come in by DMA, one line ahead, into SRAM: reading them
 * with the CPU (uncached, 640 bytes at about 47 MB/s) took 14 of the 32 us
 * of a line, time core 1 now spends drawing. */
static int fetch_ch = -1;
#if !DX_VIDEO_PIO /* (PIO: the CPU reads the PSRAM rows; its DMA channels are the video's) */
static uint32_t stage_buf[2][DX_W / 4] __attribute__((section(".scratch_x.dx_stage")));
#endif
static volatile bool fetched_ok; /* stage_buf[next & 1] holds the next line */

#if !DX_VIDEO_PIO
static inline void __not_in_flash_func(fetch_line)(uint32_t row) {
    dma_channel_hw_t *c = &dma_hw->ch[fetch_ch];
    c->read_addr = (uintptr_t)(scanout + row * DX_W);
    c->write_addr = (uintptr_t)stage_buf[row & 1];
    c->al1_transfer_count_trig = DX_W / 4;
}
#endif

/* the flicker check (plat_frank.c "flick"): the rows' hashes as scanned
 * since the last flip */
volatile bool dx_flk_on;
uint32_t dx_flk_scan[DX_H][DX_FLK_SCANS] __attribute__((section(".psram_bss"))); /* SRAM is short; */
volatile uint8_t dx_flk_n[DX_H] __attribute__((section(".psram_bss")));          /* only while "flick on" */

uint32_t __not_in_flash_func(dx_video_row_hash)(const uint8_t *row) {
    const uint32_t *w = (const uint32_t *)row;
    uint32_t h = 2166136261u;
    for (int i = 0; i < DX_W / 4; i++) h = (h ^ w[i]) * 16777619u;
    return h;
}

/* the flicker check's record of a row's hash */
static inline void __not_in_flash_func(flk_note)(uint32_t out_line, uint32_t h) {
    if (out_line < DX_H) {
        uint32_t n = dx_flk_n[out_line];
        bool seen = false;
        for (uint32_t j = 0; j < n; j++) seen = seen || dx_flk_scan[out_line][j] == h;
        if (!seen && n < DX_FLK_SCANS) {
            dx_flk_scan[out_line][n] = h;
            dx_flk_n[out_line] = (uint8_t)(n + 1);
        }
    }
}

#if DX_VIDEO_PIO
/* core 1, hdmi_pio's IRQ: row 0..479, two lines before it is sent */
static const uint8_t *__not_in_flash_func(on_row)(uint32_t row) {
    const uint32_t req = hold_req;
    hold_ack = req;
    cur_line = row;
    const uint8_t *base = (req || !scanout) ? fb : scanout;
    const uint8_t *src = base + row * DX_W;
    const dx_cursor_t *c = cursor_cur;
    const bool on_cursor = c && row - (uint32_t)c->y < c->h;
    const bool flk = dx_flk_on && !req; /* (its table is in PSRAM: not while the flash is written) */
    if (base == fb && !on_cursor && !flk) return src;
    const uint32_t *s = (const uint32_t *)src;
    if (flk) {
        uint32_t h = 2166136261u;
        for (int i = 0; i < DX_W / 4; i++) {
            uint32_t w = s[i];
            h = (h ^ w) * 16777619u;
            row_buf[i] = w;
        }
        flk_note(row, h);
    } else {
        for (int i = 0; i < DX_W / 4; i++) row_buf[i] = s[i];
    }
    if (on_cursor) {
        uint32_t cy = row - (uint32_t)c->y;
        const uint8_t *px = c->pixels + cy * c->w;
        const uint8_t *mask = c->mask + cy * ((c->w + 7u) >> 3);
        uint8_t *d8 = (uint8_t *)row_buf;
        int x0 = c->x;
        for (int i = 0; i < c->w; i++) {
            int x = x0 + i;
            if ((unsigned)x < DX_W && (mask[i >> 3] >> (i & 7) & 1)) d8[x] = px[i];
        }
    }
    return (const uint8_t *)row_buf;
}
#else
static void __not_in_flash_func(on_line)(uint32_t out_line, psxv_line_t *line) {
    uint32_t *dst = line_buf[out_line & (NSLOT - 1)];
    const uint32_t req = hold_req;
    const uint32_t *src;
    if (req || !scanout || fetch_ch < 0) {
        /* the SRAM frame (or the CPU reads the PSRAM: no DMA channel) */
        if (fetch_ch >= 0) dma_channel_wait_for_finish_blocking((uint)fetch_ch);
        hold_ack = req;
        fetched_ok = false;
        const uint8_t *base = (req || !scanout) ? fb : scanout;
        src = (const uint32_t *)(base + out_line * DX_W);
    } else {
        hold_ack = req;
        if (fetched_ok) {
            dma_channel_wait_for_finish_blocking((uint)fetch_ch);
            src = stage_buf[out_line & 1];
        } else {
            src = (const uint32_t *)(scanout + out_line * DX_W); /* the pipe is starting */
        }
        /* the next line (after the last, the first: the vertical blank is
         * longer than one line) */
        fetch_line(out_line + 1 < DX_H ? out_line + 1 : 0);
        fetched_ok = true;
    }
    const uint16_t *p = pals[pal_front];
    cur_line = out_line;
    if (!dx_flk_on || req) { /* the check's table is in PSRAM: not while the flash is written */
        for (int i = 0; i < DX_W / 4; i++) {
            uint32_t s = src[i];
            dst[2 * i] = p[s & 0xff] | (uint32_t)p[(s >> 8) & 0xff] << 16;
            dst[2 * i + 1] = p[(s >> 16) & 0xff] | (uint32_t)p[s >> 24] << 16;
        }
    } else {
        /* the flicker check: what this row showed, as a hash */
        uint32_t h = 2166136261u;
        for (int i = 0; i < DX_W / 4; i++) {
            uint32_t s = src[i];
            h = (h ^ s) * 16777619u;
            dst[2 * i] = p[s & 0xff] | (uint32_t)p[(s >> 8) & 0xff] << 16;
            dst[2 * i + 1] = p[(s >> 16) & 0xff] | (uint32_t)p[s >> 24] << 16;
        }
        flk_note(out_line, h);
    }
    const dx_cursor_t *c = cursor_cur;
    if (c && out_line - (uint32_t)c->y < c->h) {
        uint32_t row = out_line - (uint32_t)c->y;
        const uint8_t *px = c->pixels + row * c->w;
        const uint8_t *mask = c->mask + row * ((c->w + 7u) >> 3);
        uint16_t *d16 = (uint16_t *)dst;
        int x0 = c->x;
        for (int i = 0; i < c->w; i++) {
            int x = x0 + i;
            if ((unsigned)x < DX_W && (mask[i >> 3] >> (i & 7) & 1)) d16[x] = p[px[i]];
        }
    }
    line->pixels = (const uint16_t *)dst;
    line->mode = PSXV_LINE_NATIVE;
}
#endif

/* the next cursor (NULL: none), shown from the next line on; its buffers
 * must stay unchanged while shown (the caller alternates two) */
void dx_video_set_cursor(const dx_cursor_t *c) {
    cursor_wait = NULL;
    if (!c) {
        cursor_cur = NULL;
        return;
    }
    dx_cursor_t *slot = &cursor_slot[cursor_next];
    *slot = *c;
    __dmb();
    cursor_cur = slot;
    cursor_next = (cursor_next + 1) & 7;
}

void dx_video_set_cursor_vsync(const dx_cursor_t *c) {
    cursor_wait = NULL;
    dx_cursor_t *slot = &cursor_slot[cursor_next];
    *slot = *c;
    cursor_wait_for = cursor_cur;
    __dmb();
    cursor_wait = slot;
    cursor_next = (cursor_next + 1) & 7;
}

const dx_cursor_t *dx_video_cursor(void) { return cursor_cur; }

void dx_video_init(void) {
#if DX_VIDEO_PIO
    hdmi_pio_set_row_callback(on_row);
    hdmi_pio_set_hires(true); /* (its memory: hires_mem, lent above) */
#else
    psxv_set_line_callback(on_line);
#endif
    psxv_set_vsync_callback(on_vsync);
}

uint8_t *dx_video_front(void) { return fb; }

void dx_video_set_scanout(const uint8_t *front) {
#if DX_VIDEO_PIO
    fetched_ok = false; /* (no DMA: the row callback reads it) */
    scanout = front;
#else
    if (front && fetch_ch < 0) {
        int ch = dma_claim_unused_channel(false);
        if (ch >= 0) {
            dma_channel_config c = dma_channel_get_default_config((uint)ch);
            channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
            channel_config_set_read_increment(&c, true);
            channel_config_set_write_increment(&c, true);
            dma_channel_configure((uint)ch, &c, stage_buf[0], front, DX_W / 4, false);
            fetch_ch = ch;
        }
    }
    fetched_ok = false;
    scanout = front;
#endif
}

/* the scan-out off / back on the PSRAM (flash writes); waits for core 1 */
void __not_in_flash_func(dx_video_hold_psram)(bool hold) {
    hold_req = hold ? 1u : 0u;
    if (!hold || !scanout) return;
    uint32_t t0 = time_us_32();
    while (hold_ack != 1u && time_us_32() - t0 < 200) tight_loop_contents();
}

uint32_t dx_video_scanline(void) {
#if DX_VIDEO_PIO
    return dx_video_beam();
#else
    return cur_line;
#endif
}

/* The line being sent, 0 the first active one (psxv_beam_line's count). PIO:
 * from the time since the vsync callback, which hdmi_pio runs with line 481
 * going out (DX_H + 1) */
uint32_t __not_in_flash_func(dx_video_beam)(void) {
#if DX_VIDEO_PIO
    uint32_t lines = (uint32_t)((float)(time_us_32() - vsync_us) * (1.0f / PSXV_LINE_US));
    return (DX_H + 1 + lines) % PSXV_TOTAL_LINES;
#else
    return psxv_beam_line();
#endif
}

void dx_video_wait_vsync(void) {
    uint32_t n = dx_vsync_count;
    while (dx_vsync_count == n) tight_loop_contents();
}

void dx_video_set_palette(const uint8_t *rgb, int stride) {
#if DX_VIDEO_PIO
    hdmi_pio_load_palette(rgb, stride); /* (waits for one still pending) */
    hdmi_pio_show_palette();
#else
    /* the slot neither shown nor waiting (the IRQ may take the waiting one
     * meanwhile: never this one) */
    const int front = pal_front, pending = pal_pending;
    int n = 0;
    while (n == front || n == pending) n++;
    for (int i = 0; i < 256; i++, rgb += stride)
        pals[n][i] = (uint16_t)((rgb[2] >> 3) << 10 | (rgb[1] >> 3) << 5 | rgb[0] >> 3);
    __dmb();
    pal_pending = n;
#endif
}
