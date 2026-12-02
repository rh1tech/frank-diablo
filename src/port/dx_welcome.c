/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The welcome screen, on black as the game's own title is. Once the card is
 * read, the game's burning DIABLO logo (ui_art\logo.pcx from the MPQ: the
 * title screen's 15 frames, read with the engine's libmpq) at the top,
 * animated, in its own palette; under it the version, a gold rule that
 * fades out at both ends, the boot log (the newest line brightest), another
 * rule and the board and the port. Before that, and while there is no card
 * or no game on it, an error screen in the same style: what is wrong in
 * large red letters, what to do, a waiting line that keeps moving.
 *
 * Drawn into the frame the game draws into later (dx_video_front(), SRAM):
 * a logo frame is copied in only once the beam is past the logo's rows and
 * before it comes round again, so no line is ever sent half drawn. The
 * frames are on the PSRAM heap (the SRAM is the frame's), freed before the
 * game starts (welcome_end). Animated from the boot's waits (welcome_tick),
 * never from an interrupt: nothing runs while the flash cache is written.
 */
#include "dx_welcome.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "font6x8.h"
#include "dx_video.h"
#include "hardware/clocks.h"
#include "hardware/structs/qmi.h"
#include "pico/stdlib.h"

#ifndef DX_VERSION
#define DX_VERSION "?"
#endif

#define W DX_W
#define H DX_H

/* the engine's MPQ reader (devilutionX/dist/libmpq-src) */
typedef struct mpq_archive mpq_archive_s;
typedef int64_t libmpq__off_t;
extern int32_t libmpq__archive_open(mpq_archive_s **a, const char *path, libmpq__off_t offset);
extern int32_t libmpq__archive_close(mpq_archive_s *a);
extern int32_t libmpq__file_number(mpq_archive_s *a, const char *name, uint32_t *number);
extern int32_t libmpq__file_size_unpacked(mpq_archive_s *a, uint32_t number, libmpq__off_t *size);
extern int32_t libmpq__file_read_with_filename(mpq_archive_s *a, uint32_t number, const char *name, uint8_t *out,
                                               libmpq__off_t size, libmpq__off_t *got);

/* ---- colours: picked from the palette shown (the boot's, then the logo's) ---- */

static uint8_t pal[256][3] __attribute__((section(".psram_bss")));
#define N_RULE 12   /* the rules' fade, black to gold */
static uint8_t c_black, c_text, c_dim, c_faint, c_gold, c_red, c_red_dk, c_white, c_rule[N_RULE];

static uint8_t nearest(int r, int g, int b) {
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < 256; i++) {
        if (i == 250) continue;   /* the logo's transparent colour */
        const int dr = pal[i][0] - r, dg = pal[i][1] - g, db = pal[i][2] - b;
        const int d = 2 * dr * dr + 4 * dg * dg + db * db;
        if (d < bd) bd = d, best = i;
    }
    return (uint8_t)best;
}

/* what the screen asks of a palette */
static const uint8_t want[][3] = {
    {0, 0, 0}, {215, 200, 170}, {140, 128, 110}, {80, 72, 62}, {225, 175, 70}, {205, 25, 12}, {110, 10, 4},
    {255, 250, 235},
};
#define N_WANT ((int)(sizeof(want) / sizeof(want[0])))

static void rule_rgb(int k, int *r, int *g, int *b) {   /* k = 0..N_RULE-1, dark to gold */
    *r = 200 * (k + 1) / N_RULE, *g = 150 * (k + 1) / N_RULE, *b = 60 * (k + 1) / N_RULE;
}

static void pick_colours(void) {
    uint8_t *c[] = {&c_black, &c_text, &c_dim, &c_faint, &c_gold, &c_red, &c_red_dk, &c_white};
    for (int i = 0; i < N_WANT; i++) *c[i] = nearest(want[i][0], want[i][1], want[i][2]);
    for (int k = 0; k < N_RULE; k++) {
        int r, g, b;
        rule_rgb(k, &r, &g, &b);
        c_rule[k] = nearest(r, g, b);
    }
}

/* the boot's own palette: exactly what the screen asks */
static void boot_palette(void) {
    memset(pal, 0, sizeof(pal));
    memcpy(pal, want, sizeof(want));
    for (int k = 0; k < N_RULE; k++) {
        int r, g, b;
        rule_rgb(k, &r, &g, &b);
        pal[N_WANT + k][0] = (uint8_t)r, pal[N_WANT + k][1] = (uint8_t)g, pal[N_WANT + k][2] = (uint8_t)b;
    }
    pick_colours();
    dx_video_set_palette(&pal[0][0], 3);
}

/* ---- text: the 6x8 font at 2x or 3x, with a shadow ---- */

static uint8_t *fb;

static void glyph(int x, int y, char ch, int s, uint8_t c) {
    const unsigned u = (unsigned char)ch;
    const uint8_t *g = font6x8[(u >= 32 && u < 127) ? u - 32 : '?' - 32];
    for (int r = 0; r < 8; r++)
        for (int k = 0; k < 6; k++) {
            if (!(g[r] & (0x80 >> k))) continue;
            for (int dy = 0; dy < s; dy++) {
                const int py = y + s * r + dy;
                if (py < 0 || py >= H) continue;
                for (int dx = 0; dx < s; dx++) {
                    const int px = x + s * k + dx;
                    if (px >= 0 && px < W) fb[py * W + px] = c;
                }
            }
        }
}

static void text(int x, int y, const char *str, int s, uint8_t c) {
    for (int i = 0; str[i]; i++) glyph(x + s / 2 + 6 * s * i, y + s / 2, str[i], s, c_black);   /* the shadow */
    for (int i = 0; str[i]; i++) glyph(x + 6 * s * i, y, str[i], s, c);
}

static void text_center(int y, const char *s, int scale, uint8_t c) {
    text((W - 6 * scale * (int)strlen(s)) / 2, y, s, scale, c);
}

static void fill(int x0, int y0, int x1, int y1, uint8_t c) {
    for (int y = y0; y < y1; y++) memset(fb + y * W + x0, c, (size_t)(x1 - x0));
}

/* a gold hairline that fades into the black at both ends, a dark line under it */
static void rule(int y, int half) {
    for (int x = -half; x < half; x++) {
        const int d = x < 0 ? -x : x;
        const int k = (half - d) * (N_RULE * 3) / half;   /* the last third of each half fades */
        fb[y * W + W / 2 + x] = c_rule[k >= N_RULE ? N_RULE - 1 : k];
        if (k > 2) fb[(y + 1) * W + W / 2 + x] = c_red_dk;
    }
}

/* ---- the game's logo ---- */

#define LOGO_FRAMES 15
#define LOGO_Y 10
static uint8_t *logo;   /* the frames, one under the other */
static int logo_w, logo_h, logo_x, logo_frame;   /* logo_h: one frame's */
static bool logo_on;

/* ui_art\logo.pcx: 8-bit PCX (RLE runs of 0xC0 | n), its palette at the end */
static bool load_logo(const char *mpq_path) {
    mpq_archive_s *a = NULL;
    if (libmpq__archive_open(&a, mpq_path, -1) != 0) return false;
    static const char name[] = "ui_art\\logo.pcx";
    uint32_t n;
    libmpq__off_t size = 0, got = 0;
    bool ok = false;
    uint8_t *file = NULL;
    if (libmpq__file_number(a, name, &n) == 0 && libmpq__file_size_unpacked(a, n, &size) == 0 && size > 128 + 769 &&
        (file = malloc((size_t)size)) && libmpq__file_read_with_filename(a, n, name, file, size, &got) == 0 &&
        got == size && file[size - 769] == 0x0C) {
        const int w = (file[8] | file[9] << 8) - (file[4] | file[5] << 8) + 1;
        const int h = (file[10] | file[11] << 8) - (file[6] | file[7] << 8) + 1;
        const int bpl = file[66] | file[67] << 8;
        if (w > 0 && w <= W && h % LOGO_FRAMES == 0 && h / LOGO_FRAMES <= 240 && bpl >= w &&
            (logo = malloc((size_t)w * h))) {
            const uint8_t *s = file + 128, *end = file + size - 769;
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < bpl && s < end;) {
                    int run = 1;
                    uint8_t v = *s++;
                    if ((v & 0xC0) == 0xC0 && s < end) run = v & 0x3F, v = *s++;
                    for (; run-- > 0 && x < bpl; x++)
                        if (x < w) logo[y * w + x] = v;
                }
            }
            memcpy(pal, file + size - 768, 768);
            logo_w = w, logo_h = h / LOGO_FRAMES, logo_x = (W - w) / 2;
            ok = true;
        }
    }
    free(file);
    libmpq__archive_close(a);
    return ok;
}

/* a frame into the screen, its transparent colour (250) black */
static void draw_logo(int frame) {
    const uint8_t *src = logo + (size_t)frame * logo_h * logo_w;
    for (int y = 0; y < logo_h; y++) {
        uint8_t *d = fb + (LOGO_Y + y) * W + logo_x;
        const uint8_t *s = src + y * logo_w;
        for (int x = 0; x < logo_w; x++) d[x] = s[x] == 250 ? c_black : s[x];
    }
}

/* ---- the log: the newest line brightest, the older ones fading ---- */

#define LOG_ROWS 6
#define LOG_COLS 46
#define LOG_X ((W - 12 * LOG_COLS) / 2)
static char log_text[LOG_ROWS][LOG_COLS + 1];
static uint8_t log_colour[LOG_ROWS];
static int log_n, log_y0;   /* log_y0: where the lines start (below the logo) */

static void draw_log(void) {
    fill(0, log_y0, W, log_y0 + 18 * LOG_ROWS, c_black);
    for (int i = 0; i < log_n; i++) {
        const int age = log_n - 1 - i;   /* 0: the newest */
        uint8_t c = age == 0 ? c_text : age < 3 ? c_dim : c_faint;
        if (log_colour[i] == WELCOME_RED) c = c_red;
        else if (log_colour[i] == WELCOME_GOLD && age < 3) c = c_gold;
        text(LOG_X, log_y0 + 18 * i, log_text[i], 2, c);
    }
}

void welcome_log(int colour, const char *text_) {
    if (!fb) return;
    const char *t = text_;
    /* one line per line of the text; the oldest scroll away */
    while (*t) {
        if (*t == '\n') {
            t++;
            continue;
        }
        if (log_n == LOG_ROWS) {
            memmove(log_text[0], log_text[1], sizeof(log_text[0]) * (LOG_ROWS - 1));
            memmove(log_colour, log_colour + 1, LOG_ROWS - 1);
            log_n--;
        }
        int n = 0;
        while (t[n] && t[n] != '\n') n++;
        const int k = n < LOG_COLS ? n : LOG_COLS;
        memcpy(log_text[log_n], t, (size_t)k);
        log_text[log_n][k] = 0;
        log_colour[log_n] = (uint8_t)colour;
        log_n++;
        t += n;
    }
    if (!fb) return;
    draw_log();
}

/* ---- the screen ---- */

static uint32_t shown_us, last_frame_us, last_wait_us;
static const char *err_title, *err_hint1, *err_hint2;
static int wait_dots;

#define FOOT_RULE 410
static void draw_footer(void) {
    rule(FOOT_RULE, 250);
    char line[64];
    const unsigned sys = (unsigned)(clock_get_hz(clk_sys) / 1000000);
    const unsigned pdiv = (qmi_hw->m[1].timing & QMI_M1_TIMING_CLKDIV_BITS) >> QMI_M1_TIMING_CLKDIV_LSB;
    const unsigned fdiv = (qmi_hw->m[0].timing & QMI_M0_TIMING_CLKDIV_BITS) >> QMI_M0_TIMING_CLKDIV_LSB;
    snprintf(line, sizeof(line), DX_BOARD_LABEL "  CPU %u  PSRAM %u  FLASH %u MHz", sys, pdiv ? sys / pdiv : 0,
             fdiv ? sys / fdiv : 0);
    text_center(FOOT_RULE + 12, line, 2, c_faint);
    text_center(FOOT_RULE + 32, "Port (c) 2026 Mikhail Matveev", 2, c_dim);
    text_center(FOOT_RULE + 50, "github.com/rh1tech/frank-diablo", 2, c_red_dk);
}

/* the waiting line of an error screen: its dots go round */
static void draw_wait(void) {
    static const char *const dots[] = {"   ", ".  ", ".. ", "..."};
    char line[40];
    snprintf(line, sizeof(line), "Waiting%s", dots[wait_dots & 3]);
    fill(0, 330, W, 348, c_black);
    text_center(330, line, 2, c_faint);
}

static void draw_screen(void) {
    memset(fb, c_black, (size_t)W * H);
    char line[64];
    if (err_title) {
        /* the error screen: the name, what went wrong, what to do */
        text_center(70, "frank-diablo " DX_VERSION, 2, c_gold);
        text_center(92, "Diablo (c) 1996 Blizzard Entertainment", 2, c_faint);
        rule(124, 220);
        text_center(170, err_title, 4, c_red);
        if (err_hint1) text_center(240, err_hint1, 2, c_text);
        if (err_hint2) text_center(262, err_hint2, 2, c_text);
        rule(306, 220);
        draw_wait();
        log_y0 = H;   /* no log on it */
        draw_footer();
        return;
    }
    const int y = logo_on ? LOGO_Y + logo_h + 4 : 120;
    snprintf(line, sizeof(line), "frank-diablo %s  -  for RP2350", DX_VERSION);
    text_center(y, line, 2, c_gold);
    text_center(y + 20, "Diablo (c) 1996 Blizzard Entertainment", 2, c_faint);
    rule(y + 48, 250);
    log_y0 = y + 62;
    if (log_y0 + 18 * LOG_ROWS > FOOT_RULE - 6) log_y0 = FOOT_RULE - 6 - 18 * LOG_ROWS;
    draw_log();
    draw_footer();
    if (logo_on) draw_logo(logo_frame);
}

void welcome_init(void) {
    fb = dx_video_front();
    boot_palette();
    draw_screen();
    shown_us = time_us_32();
}

void welcome_error(const char *title, const char *hint1, const char *hint2) {
    if (!fb || (err_title == title && err_hint1 == hint1)) return;
    err_title = title, err_hint1 = hint1, err_hint2 = hint2;
    draw_screen();
}

void welcome_error_clear(void) {
    if (!fb || !err_title) return;
    err_title = err_hint1 = err_hint2 = NULL;
    draw_screen();
}

void welcome_logo(const char *mpq_path) {
    if (!fb || !load_logo(mpq_path)) return;
    /* the logo's palette for the whole screen: black first, so the change
     * shows nothing in the wrong colours */
    memset(fb, 0, (size_t)W * H);
    dx_video_wait_vsync();
    pick_colours();
    dx_video_set_palette(&pal[0][0], 3);
    dx_video_wait_vsync();
    dx_video_wait_vsync();
    logo_on = true;
    logo_frame = 0;
    draw_screen();
    shown_us = last_frame_us = time_us_32();   /* the welcome's time counts from here */
}

/* The logo's next frame, about 20 a second, copied in behind the beam (once
 * it has sent the logo's last row, before the next frame's first); on an
 * error screen, its waiting line. */
void welcome_tick(void) {
    if (!fb) return;
    const uint32_t now = time_us_32();
    if (err_title) {
        if (now - last_wait_us >= 400000) {
            last_wait_us = now;
            wait_dots++;
            draw_wait();
        }
        return;
    }
    if (!logo_on || now - last_frame_us < 50000) return;
    const uint32_t line = dx_video_scanline();
    if (line < (uint32_t)(LOGO_Y + logo_h) || line >= 470) return;   /* not now: the next call */
    last_frame_us = now;
    logo_frame = (logo_frame + 1) % LOGO_FRAMES;
    draw_logo(logo_frame);
}

uint32_t welcome_shown_ms(void) { return fb ? (time_us_32() - shown_us) / 1000u : 0; }

void welcome_end(void) {
    logo_on = false;
    free(logo);
    logo = NULL;
}

#if DX_CONSOLE_USB
/* "shot" while the welcome is up: the frame and the palette shown, as the
 * game's own shot sends them (tools/console.py shot) */
void welcome_shot(void) {
    extern int cdc_xfer_send_frame(const uint8_t *fb, const uint8_t (*pal)[4], int w, int h);
    static uint8_t pal4[256][4] __attribute__((section(".psram_bss")));
    for (int i = 0; i < 256; i++) memcpy(pal4[i], pal[i], 3);
    if (fb) cdc_xfer_send_frame(fb, (const uint8_t (*)[4])pal4, W, H);
}
#endif
