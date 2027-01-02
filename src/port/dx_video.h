/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* 640x480 8-bit paletted screen on HDMI (frank-sdk: HSTX, or PIO, on core 1). */

#ifndef DX_VIDEO_H
#define DX_VIDEO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DX_W 640
#define DX_H 480
/* 640x480@60 as psx_video sends it (frank-sdk): 525 lines of 800 pixels at
 * 25.2 MHz; the frame pacing counts in lines */
#ifndef PSXV_TOTAL_LINES
#define PSXV_TOTAL_LINES 525
#define PSXV_LINE_US 31.746f
#endif

/* Before psxv_start(): hooks the line and vsync callbacks. */
void dx_video_init(void);

/* The 8-bit frame in SRAM (DX_W * DX_H bytes): drawn into, and scanned out
 * unless a PSRAM front buffer is set. */
uint8_t *dx_video_front(void);
/* scan out this buffer instead (uncached PSRAM alias; NULL: the SRAM frame) */
void dx_video_set_scanout(const uint8_t *front);
/* around flash writes: the scan-out leaves the PSRAM (core 1 confirms) */
void dx_video_hold_psram(bool hold);

/* 256 colours, RGB at rgb[0..2], stride bytes apart. Shown from the next
 * vsync (waits if a palette change is still pending). */
void dx_video_set_palette(const uint8_t *rgb, int stride);

void dx_video_wait_vsync(void);
extern volatile uint32_t dx_vsync_count;

/* A cursor overlaid at scan-out: w x h palette indices, a mask bit per
 * pixel (1: drawn), its top left at x, y (may be off screen). */
typedef struct {
    const uint8_t *pixels;
    const uint8_t *mask;
    int16_t x, y;
    uint16_t w, h;
} dx_cursor_t;
void dx_video_set_cursor(const dx_cursor_t *c);
/* shown from the next vsync on, unless another is set before */
void dx_video_set_cursor_vsync(const dx_cursor_t *c);
const dx_cursor_t *dx_video_cursor(void);

/* The output line being sent (0..479 active, 480.. blanking). */
uint32_t dx_video_scanline(void);
/* the same as the scan's own counter (HSTX: psxv_beam_line; PIO: by the clock) */
uint32_t dx_video_beam(void);

/* the flicker check: while on, each scanned row's hash (of its 8-bit
 * pixels, the cursor not included), up to DX_FLK_SCANS different ones per
 * row since the flip that last cleared dx_flk_n */
#define DX_FLK_SCANS 2
extern volatile bool dx_flk_on;
extern uint32_t dx_flk_scan[DX_H][DX_FLK_SCANS];
extern volatile uint8_t dx_flk_n[DX_H];
uint32_t dx_video_row_hash(const uint8_t *row);

#ifdef __cplusplus
}
#endif

#endif /* DX_VIDEO_H */
