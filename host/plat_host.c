/*
 * frank-diablo — host test build: src/sdl/plat.h on macOS / Linux, headless.
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The same engine, SDL subset and harness as the board, with no window:
 * input comes from a script (DX_SCRIPT=file, lines "MS COMMAND", MS since
 * the start, COMMAND as on the board's console: see src/port/dx_harness.c),
 * frames are saved as PPM on request ("shot FILE" in the script, or
 * DX_SHOTS=N: every Nth frame to build/host/frame_NNNNN.ppm).
 */

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <malloc/malloc.h>

#include "SDL.h"
#include "dx_harness.h"
#include "plat.h"

static void heap_sample(void);
static int host_split_override = -1;
static uint8_t *fb;
static int fb_w, fb_h;
static uint8_t pal[256][4];
static uint64_t t0_us;
static unsigned frames;
static int shots_every;

static uint64_t now_us(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000u + (uint64_t)tv.tv_usec;
}

uint32_t plat_ticks_ms(void) {
    if (!t0_us) t0_us = now_us();
    return (uint32_t)((now_us() - t0_us) / 1000);
}

void plat_delay_ms(uint32_t ms) { usleep(ms * 1000); }

uint8_t *plat_video_init(int w, int h) {
    fb_w = w;
    fb_h = h;
    fb = (uint8_t *)calloc((size_t)w, (size_t)h);
    const char *e = getenv("DX_SHOTS");
    shots_every = e ? atoi(e) : 0;
    return fb;
}

int dx_save_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%d %d\n255\n", fb_w, fb_h);
    for (int i = 0; i < fb_w * fb_h; i++) fwrite(pal[fb[i]], 1, 3, f);
    fclose(f);
    printf("saved %s\n", path);
    return 0;
}

uint8_t *plat_video_flip(void) {
    frames++;
    heap_sample();
    dx_harness_frame(frames);
    if (shots_every && frames % (unsigned)shots_every == 0) {
        char name[64];
        snprintf(name, sizeof(name), "build/host/frame_%05u.ppm", frames);
        dx_save_ppm(name);
    }
    return NULL;
}

void plat_video_set_palette(const uint8_t *colors, int first, int n) {
    for (int i = 0; i < n && first + i < 256; i++) memcpy(pal[first + i], colors + 4 * i, 4);
}

/* "mem": the heap in use (the board has about 7.5 MB of PSRAM heap) */
static size_t heap_peak;
static void heap_sample(void) {
    malloc_statistics_t st;
    malloc_zone_statistics(NULL, &st);
    if (st.size_in_use > heap_peak) heap_peak = st.size_in_use;
}

static int host_bands;
int dx_host_command(const char *line) {
    {
        int split;
        if (sscanf(line, "split %d", &split) == 1) {
            setenv("DX_SPLIT", "0", 1);
            extern int dx_render_split(void);
            (void)dx_render_split;
            host_split_override = split;
            printf("OK split %d\n", split);
            return 1;
        }
    }
    if (sscanf(line, "bands %d", &host_bands) == 1) {
        printf("OK bands %d\n", host_bands);
        return 1;
    }
    if (!strncmp(line, "tcache", 6)) { /* the tile cache (scrollrt.cpp), as on the board */
        extern int dx_tile_cache;
        extern uint32_t dx_stat_cache_hits;
        dx_tile_cache = strstr(line, "off") == NULL;
        printf("OK tcache %s (hits so far %u)\n", dx_tile_cache ? "on" : "off", (unsigned)dx_stat_cache_hits);
        return 1;
    }
    if (!strcmp(line, "audio")) {
        extern int dx_aulib_active(void);
        extern void dx_aulib_stats(unsigned *plays, unsigned *fails, unsigned *max_active);
        unsigned plays, fails, max_active;
        dx_aulib_stats(&plays, &fails, &max_active);
        printf("AUDIO streams %d (max %u since) plays %u failed %u\n", dx_aulib_active(), max_active, plays, fails);
        return 1;
    }
    if (!strcmp(line, "mem")) {
        malloc_statistics_t st;
        malloc_zone_statistics(NULL, &st);
        heap_sample();
        printf("MEM in use %zu KB, peak %zu KB (64-bit host)\n", st.size_in_use / 1024, heap_peak / 1024);
        return 1;
    }
    return 0;
}

/* ---- the input script ---------------------------------------------- */

static FILE *script;
static uint32_t next_ms;
static char next_cmd[160];
static int have_next;

static void read_next(void) {
    char line[200];
    have_next = 0;
    while (script && fgets(line, sizeof(line), script)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || !*p) continue;
        unsigned ms;
        int n = 0;
        if (sscanf(p, "%u %n", &ms, &n) < 1) continue;
        next_ms = ms;
        snprintf(next_cmd, sizeof(next_cmd), "%s", p + n);
        next_cmd[strcspn(next_cmd, "\r\n")] = 0;
        have_next = 1;
        return;
    }
}

/* the mix, pulled at the real-time rate; DX_WAV=file records it */
extern void dx_aulib_mix(int16_t *out, int frames);
static void pump_audio(void) {
    static uint64_t frames_done;
    static FILE *wav;
    static int opened;
    if (!opened) {
        opened = 1;
        const char *w = getenv("DX_WAV");
        if (w && (wav = fopen(w, "wb"))) {
            static const uint8_t h[44] = {'R','I','F','F',0xff,0xff,0xff,0x7f,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,2,0,
                0x22,0x56,0,0,0x88,0x58,1,0,4,0,16,0,'d','a','t','a',0xff,0xff,0xff,0x7f};
            fwrite(h, 1, 44, wav);
        }
    }
    uint64_t due = (uint64_t)plat_ticks_ms() * 22050 / 1000;
    while (frames_done < due) {
        int16_t buf[2 * 256];
        int n = due - frames_done > 256 ? 256 : (int)(due - frames_done);
        dx_aulib_mix(buf, n);
        if (wav) fwrite(buf, 4, (size_t)n, wav);
        frames_done += (uint64_t)n;
    }
    extern void dx_aulib_service(void);
    dx_aulib_service();
    if (wav) fflush(wav);
}

void plat_pump_events(void) {
    pump_audio();
    static int opened;
    if (!opened) {
        opened = 1;
        const char *path = getenv("DX_SCRIPT");
        if (path && !(script = fopen(path, "r"))) fprintf(stderr, "no script %s\n", path);
        read_next();
    }
    dx_harness_poll();
    while (have_next && plat_ticks_ms() >= next_ms) {
        printf("[%6u ms, frame %u] %s\n", plat_ticks_ms(), frames, next_cmd);
        if (!strncmp(next_cmd, "quit", 4)) {
            printf("frames %u in %u ms\n", frames, plat_ticks_ms());
            fflush(stdout);
            exit(0);
        }
        if (!dx_host_command(next_cmd)) dx_harness_command(next_cmd);
        read_next();
    }
}

/* band drawing hooks (engine/render/scrollrt.cpp): the host draws in one go */
int dx_band_rows(void) {
    return host_bands;
}
static pthread_mutex_t band_mutex = PTHREAD_MUTEX_INITIALIZER;
int dx_band_take(int n, const int *y, const int *h, volatile uint8_t *taken, int top, int first) {
    (void)y;
    (void)h;
    (void)top;
    int pick = -1;
    pthread_mutex_lock(&band_mutex);
    for (int i = first; i < n && pick < 0; i++)
        if (!taken[i]) pick = i;
    if (pick >= 0) taken[pick] = 1;
    pthread_mutex_unlock(&band_mutex);
    return pick;
}
/* DX_BANDCORES=1: the bands drawn by one thread (default both) */
int dx_band_cores(void) {
    return host_bands > 0 && !(getenv("DX_BANDCORES") && atoi(getenv("DX_BANDCORES")) == 1) ? 2 : 1;
}
static pthread_mutex_t draw_mutex = PTHREAD_MUTEX_INITIALIZER;
void dx_lock(void) { pthread_mutex_lock(&draw_mutex); }
void dx_unlock(void) { pthread_mutex_unlock(&draw_mutex); }

int dx_assets_in_ram = 1;
int dx_view_replay = 1, dx_tile_prefetch = 1, dx_band_interlace = 1, dx_sprite_prefetch = 1;
size_t dx_heap_psram_free(void) { return (size_t)64 << 20; }
void *dx_persist_malloc(size_t n) { return malloc(n); }
void dx_panel_begin(int y, int h) { (void)y; (void)h; }
void dx_panel_end(void) {}
void dx_prefetch(void *dst, const void *src, uint32_t words) { memcpy(dst, src, (size_t)words * 4); }
void dx_prefetch_wait(void) {}
void dx_audio_lock(void) {}
void dx_audio_unlock(void) {}
uint32_t dx_time_us(void) { struct timeval tv; gettimeofday(&tv, NULL); return (uint32_t)(tv.tv_sec * 1000000 + tv.tv_usec); }
void dx_phase_add(int phase, uint32_t us) { (void)phase; (void)us; }
bool dx_panel_ready(int y, int h) { (void)y; (void)h; return true; }
int dx_quality_level(void) { return getenv("DX_QUALITY") ? atoi(getenv("DX_QUALITY")) : 0; }
void dx_wait_beam_clear(int y, int h) {
    (void)y;
    (void)h;
}

/* the cursor overlay (board only): the host draws the cursor into the frame */
bool dx_cursor_overlay(void) { return false; }
bool dx_cursor_buffers(int w, int h, uint8_t **pixels, uint8_t **scratch, uint8_t **mask) {
    (void)w; (void)h; (void)pixels; (void)scratch; (void)mask;
    return false;
}
void dx_cursor_show(const uint8_t *pixels, const uint8_t *mask, int x, int y, int w, int h) {
    (void)pixels; (void)mask; (void)x; (void)y; (void)w; (void)h;
}

/* the board copies frames by DMA; nothing to wait for here */
void dx_frame_begin(void) {}

/* ---- the view drawn by "both cores": a worker thread as core 1 ---- */
#include <pthread.h>

static _Thread_local int core_id;
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_cond = PTHREAD_COND_INITIALIZER;
static void (*job_fn)(void *);
static void *job_arg;
static int job_busy;
static pthread_t worker;
static int worker_started;

int dx_core_num(void) { return core_id; }

static void *worker_main(void *unused) {
    (void)unused;
    core_id = 1;
    pthread_mutex_lock(&job_lock);
    for (;;) {
        while (!job_fn) pthread_cond_wait(&job_cond, &job_lock);
        void (*fn)(void *) = job_fn;
        void *arg = job_arg;
        pthread_mutex_unlock(&job_lock);
        fn(arg);
        pthread_mutex_lock(&job_lock);
        job_fn = NULL;
        job_busy = 0;
        pthread_cond_broadcast(&job_cond);
    }
    return NULL;
}

/* DX_SPLIT=rows or "split N": core 1's strip (default 0: one core) */
int dx_render_split(void) {
    if (host_split_override >= 0) return host_split_override;
    static int split = -1;
    if (split < 0) split = getenv("DX_SPLIT") ? atoi(getenv("DX_SPLIT")) : 0;
    return split;
}

void dx_core1_run(void (*fn)(void *), void *arg) {
    if (!worker_started) {
        worker_started = 1;
        pthread_create(&worker, NULL, worker_main, NULL);
    }
    pthread_mutex_lock(&job_lock);
    job_arg = arg;
    job_busy = 1;
    job_fn = fn;
    pthread_cond_broadcast(&job_cond);
    pthread_mutex_unlock(&job_lock);
}

void dx_core1_wait(void) {
    pthread_mutex_lock(&job_lock);
    while (job_busy) pthread_cond_wait(&job_cond, &job_lock);
    pthread_mutex_unlock(&job_lock);
}

/* ---- the board's settings and checks, which the host does not have ---- */
void platform_watchdog_feed(void) {}
int dx_audio_mix_gain(void) { return 16; }
int dx_audio_mix_soft(void) { return 0; }
int dx_fcache_verify(void) { return 0; }
const char *dx_settings_output_name(void) { return "host"; }
void dx_settings_next_output(void) {}
int dx_settings_volume(void) { return 16; }
void dx_settings_set_volume(int v) { (void)v; }
int dx_settings_mouse(void) { return 10; }
void dx_settings_set_mouse(int t) { (void)t; }
int dx_settings_mouse_invert(void) { return 0; }
void dx_settings_toggle_mouse_invert(void) {}
const char *dx_settings_clocks_name(void) { return "Clocks 126/126"; }
void dx_settings_next_clocks(void) {}
