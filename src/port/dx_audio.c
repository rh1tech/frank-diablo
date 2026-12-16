/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Sound output (after frank-quake2's q2_sound.c): the engine's mix
 * (dx_aulib_mix, src/aulib) is pulled into a ring in PSRAM, kept AHEAD
 * frames ahead of the playback position: by core 1 when the game runs
 * (dx_audio_use_core1: core 0 only feeds the streams read from files and
 * runs the engine's callbacks, dx_audio_service), else by core 0.
 *
 * One output at a time, switched while the game runs (the settings: HDMI or
 * the I2S DAC); the other one plays silence.
 * HDMI: the HSTX IRQ (core 1) takes two frames for each audio packet of four
 * at 44.1 kHz (frank-sdk's psx_video: the 22050 Hz frames interpolated
 * here), so HDMI is the clock. PIO HDMI (hdmi_pio) takes one frame a packet,
 * at 11025 Hz, and interpolates the four itself: the mean of two of the
 * mix's. That IRQ must never wait on PSRAM: a timer on core 0 copies the
 * frames about to play into a small SRAM ring.
 * I2S: frank-sdk's I2S driver (drivers/audio/i2s.c, the board file's pins):
 * its DMA IRQ (core 0) copies the ring out. Z0 and FZ: a PCM5122 DAC HAT,
 * when one answers on its I2C, takes the I2S output on its own pins instead
 * of the board's DAC (frank-sdk's frank_audio does the same: the HAT is a
 * choice someone made by plugging it in).
 *
 * Long level loads stop the pulls: the ring runs dry and plays silence.
 */

#include "dx_audio.h"

#include <stdio.h>
#include <string.h>

#include "hardware/sync.h"
#include "pico/stdlib.h"
#if DX_VIDEO_PIO
#include "hdmi_pio.h"
#else
#include "hstx_data_island_queue.h"
#endif
#include "frank/video.h"
#ifdef FRANK_HAS_AUDIO_I2S
#define DX_HAS_I2S 1      /* the board's DAC (M2, TW) or codec (NA, NB, OL) */
#include "hardware/clocks.h"
#include "i2s.h"
#if FRANK_AUDIO_I2S_DAC_ES8311
#include "es8311.h"
#endif
#if FRANK_AUDIO_I2S_DAC_TLV320DAC3100
#include "tlv320.h"
#endif
#else
#define DX_HAS_I2S 0      /* FN: HDMI only */
#endif
#if DX_HAS_I2S && defined(FRANK_HAS_AUDIO_HAT) && FRANK_AUDIO_HAT_DAC_PCM5122
#define DX_HAT 1          /* Z0, FZ */
#include "pcm5122.h"
#else
#define DX_HAT 0
#endif

#define RATE 22050
#define RING 8192         /* PSRAM, power of 2: 370 ms */
#define AHEAD 3300        /* frames mixed ahead of the playback: 150 ms */

extern void dx_aulib_mix(int16_t *out, int frames);
extern void dx_aulib_service(void);

static uint32_t ring[RING] __attribute__((section(".psram_bss"))); /* L | R << 16 */
static volatile uint32_t play_frame;   /* the next frame out */
static volatile uint32_t mixed_frame;  /* frames before it are in ring (written by the mixing core) */
static bool started;

/* the output (dx_audio_set_output, the settings): only it takes frames */
static volatile int out = DX_HAS_I2S ? DX_AUDIO_OUT_I2S : DX_AUDIO_OUT_HDMI;   /* the DAC by default: plain DVI */

/* the output's volume, 0..16 (16: as mixed), each output its own (the
 * settings). HDMI's is applied as the frames go out; the I2S DAC's on the
 * mix's sum before its clip (dx_aulib_mix): headroom for the loud scenes */
static volatile int vol_hdmi = 16, vol_i2s = 16;

int dx_audio_mix_gain(void) { return out == DX_AUDIO_OUT_I2S ? vol_i2s : 16; }
int dx_audio_mix_soft(void) { return out == DX_AUDIO_OUT_I2S; }

static inline uint32_t __not_in_flash_func(scale)(uint32_t f) {
    const int v = out == DX_AUDIO_OUT_I2S ? 16 : vol_hdmi;
    if (v >= 16) return f;
    const int l = (int16_t)f * v / 16, r = (int16_t)(f >> 16) * v / 16;
    return (uint16_t)l | (uint32_t)(uint16_t)r << 16;
}

void dx_audio_set_volume(int o, int v) {
    v = v < 0 ? 0 : v > 16 ? 16 : v;
    if (o == DX_AUDIO_OUT_I2S) vol_i2s = v;
    else vol_hdmi = v;
}

int dx_audio_volume(int o) { return o == DX_AUDIO_OUT_I2S ? vol_i2s : vol_hdmi; }

/* ---- HDMI ---- */

#define HDMI_RING 512     /* SRAM, power of 2 */
#define HDMI_AHEAD 384    /* frames copied ahead of the play position: 17 ms */
#define HDMI_COPY_US 5000

/* in SCRATCH_Y, a bank of its own: the main SRAM is the frame's (frank-sdk's
 * console and clock code took the last of it); PIO HDMI's tables take the
 * scratch banks */
#if DX_VIDEO_PIO
static uint32_t hdmi_ring[HDMI_RING];
#else
static uint32_t hdmi_ring[HDMI_RING] __attribute__((section(".scratch_y.dx_hdmi_ring")));
#endif
static volatile uint32_t copied_frame;
static repeating_timer_t copy_timer;

/* core 1, HSTX IRQ: the next frame, or silence if the copy fell behind */
static inline uint32_t __not_in_flash_func(next_frame)(void) {
    uint32_t f = play_frame;
    play_frame = f + 1;
    return (int32_t)(copied_frame - f) > 0 ? hdmi_ring[f & (HDMI_RING - 1)] : 0;
}

/* the midpoint of two frames (left | right << 16), each channel signed */
static inline uint32_t __not_in_flash_func(mid)(uint32_t a, uint32_t b) {
    const int l = ((int16_t)a + (int16_t)b) >> 1, r = ((int16_t)(a >> 16) + (int16_t)(b >> 16)) >> 1;
    return (uint16_t)l | (uint32_t)(uint16_t)r << 16;
}

#if DX_VIDEO_PIO
/* core 1, hdmi_pio's IRQ: a packet's frame (11025 Hz), the mean of two of
 * the mix's; silence while the output is I2S */
static uint32_t __not_in_flash_func(hdmi_source)(void) {
    if (out != DX_AUDIO_OUT_HDMI) return 0;
    const uint32_t a = scale(next_frame()), b = scale(next_frame());
    return mid(a, b);
}
#else
/* core 1, HSTX IRQ: a packet's four 44.1 kHz frames from two of the mix's
 * (each one, and the midpoint from the one before); silence while the
 * output is I2S */
static void __not_in_flash_func(hdmi_source)(uint32_t frames[4]) {
    static uint32_t last;
    if (out != DX_AUDIO_OUT_HDMI) {
        frames[0] = frames[1] = frames[2] = frames[3] = last = 0;
        return;
    }
    const uint32_t a = scale(next_frame()), b = scale(next_frame());
    frames[0] = mid(last, a);
    frames[1] = a;
    frames[2] = mid(a, b);
    frames[3] = b;
    last = b;
}
#endif

/* core 0, timer IRQ: the frames up to HDMI_AHEAD past the play position.
 * Frames not mixed yet go out as silence. */
static bool hdmi_copy(repeating_timer_t *t) {
    (void)t;
    if (out != DX_AUDIO_OUT_HDMI) return true;
    uint32_t p = play_frame, c = copied_frame;
    if ((int32_t)(c - p) < 0) c = p; /* stalled (flash writes): start again here */
    for (uint32_t end = p + HDMI_AHEAD; (int32_t)(end - c) > 0; c++)
        hdmi_ring[c & (HDMI_RING - 1)] = (int32_t)(mixed_frame - c) > 0 ? ring[c & (RING - 1)] : 0;
    __dmb();
    copied_frame = c;
    return true;
}

/* ---- I2S (frank-sdk's driver: its DMA IRQ on core 0) ---- */

#if DX_HAS_I2S
static i2s_config_t i2s_cfg;
static bool i2s_up;
static volatile bool i2s_mute;   /* flash writes coming: silence (dx_audio_flash_quiet) */

/* The mix's 22050 Hz frames at 88.2 kHz, four times over through a
 * low-pass FIR (80 taps, 20 for each of the four phases: flat to 8 kHz,
 * -55 dB from 12.5 kHz on). The board's TDA1387 has no filter of its own: at
 * 22050 Hz, and with each second frame the midpoint at 44.1 kHz, the images
 * of the sound (22050 - f, 44100 - f) came out of it as a harsh, overdriven
 * edge. Here they are 55 dB down, and the DAC's own ones 88.2 kHz away. */
#if FRANK_AUDIO_I2S_DAC_ES8311 || FRANK_AUDIO_I2S_DAC_TLV320DAC3100
/* The codecs: 2x, on the filter's even phases (the same low-pass at the half
 * rate). OL: the ES8311's MCLK is 256 fs from clk_sys by a whole divider,
 * which 88.2 kHz is not: 504 MHz / 256 / 45 = 43.75 kHz (0.8% slow). NA, NB:
 * the TLV320's PLL is BCLK x 60, set for 44.1 kHz (frank-sdk tlv320.c) */
#define UP 2
#else
#define UP 4
#endif
#define TAPS 20
static const int16_t fir[4][TAPS] = {
    {35, -101, 212, -365, 531, -651, 615, -198, -1423, 29912, 6316, -3509, 2337, -1552, 972, -556, 280, -119, 38, -6},
    {17, -43, 67, -56, -51, 349, -998, 2339, -5579, 24686, 15918, -5906, 3170, -1779, 955, -464, 193, -62, 11, 0},
    {0, 11, -62, 193, -464, 955, -1779, 3170, -5906, 15918, 24686, -5579, 2339, -998, 349, -51, -56, 67, -43, 17},
    {-6, 38, -119, 280, -556, 972, -1552, 2337, -3509, 6316, 29912, -1423, -198, 615, -651, 531, -365, 212, -101, 35},
};
/* the last TAPS frames of each channel, each one at hist_pos and
 * hist_pos + TAPS (a window without a wrap): hist_pos + 1 .. + TAPS, the
 * newest last */
static int16_t hist[2][2 * TAPS];
static uint32_t hist_pos;

static inline int16_t __not_in_flash_func(sat16)(int32_t v) {
    return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
}

static volatile bool i2s_in_fill; /* core 1 is in i2s_fill (dx_audio_flash_quiet waits it out) */
static void __not_in_flash_func(i2s_fill)(int idx, uint32_t *buf, uint32_t frames) {
    (void)idx;
    i2s_in_fill = true;
    __dmb();
    if (out != DX_AUDIO_OUT_I2S || i2s_mute) {
        memset(buf, 0, frames * sizeof(*buf));
        memset(hist, 0, sizeof(hist));
        __dmb();
        i2s_in_fill = false;
        return;
    }
    uint32_t p = play_frame, h = hist_pos;
    for (uint32_t i = 0; i + UP <= frames; i += UP, p++) {
        const uint32_t f = scale((int32_t)(mixed_frame - p) > 0 ? ring[p & (RING - 1)] : 0);
        h = h + 1 == TAPS ? 0 : h + 1;
        hist[0][h] = hist[0][h + TAPS] = (int16_t)f;
        hist[1][h] = hist[1][h + TAPS] = (int16_t)(f >> 16);
        const int16_t *wl = &hist[0][h + 1], *wr = &hist[1][h + 1];
        for (int ph = 0; ph < UP; ph++) {
            const int16_t *c = fir[ph * (4 / UP)];
            int32_t l = 1 << 14, r = 1 << 14;
            for (int k = 0; k < TAPS; k++) {
                l += c[k] * wl[k];
                r += c[k] * wr[k];
            }
            buf[i + ph] = (uint16_t)sat16(l >> 15) | (uint32_t)(uint16_t)sat16(r >> 15) << 16;
        }
    }
    hist_pos = h;
    play_frame = p;
    __dmb();
    i2s_in_fill = false;
}

#if DX_HAT
/* the HAT answers on its I2C (asked once a boot) */
static int8_t hat_seen = -1;
static bool hat_present(void) {
    if (hat_seen < 0) {
        hat_seen = pcm5122_detect(FRANK_AUDIO_HAT_SDA, FRANK_AUDIO_HAT_SCL);
        printf("audio: %s\n", hat_seen ? "a PCM5122 HAT answers: the I2S output is the HAT" : "no sound HAT");
    }
    return hat_seen;
}
#endif

/* the first time it is chosen: then it runs, silent while HDMI plays. On
 * core 1, which binds the I2S DMA interrupt (and its 4x filter, i2s_fill:
 * 5% of a frame) to it: core 0 is the one that draws. The interrupt reads
 * the mix's ring in PSRAM: never while the flash is written
 * (dx_audio_flash_quiet waits for a fill in progress first). */
static void i2s_bring_up_here(void) {
    i2s_cfg.sample_freq = UP * RATE; /* 88.2 kHz (the codecs: 44.1): i2s_fill's FIR */
    i2s_cfg.channel_count = 2;
#if DX_HAT
    if (hat_present()) { /* the HAT's own I2S pins, LRCK = BCLK + 1; its PLL from BCK */
        i2s_cfg.data_pin = FRANK_AUDIO_HAT_DATA;
        i2s_cfg.clock_pin_base = FRANK_AUDIO_HAT_BCLK;
        i2s_cfg.pio = PIO_INSTANCE(FRANK_PIO_I2S);
        i2s_cfg.dma_trans_count = 256;
        i2s_cfg.volume = 0;
        i2s_init(&i2s_cfg);
        i2s_set_fill_callback(i2s_fill);
        i2s_start();
        sleep_ms(20); /* the DAC's PLL locks to BCK: set it up once BCK runs */
        if (!pcm5122_init(FRANK_AUDIO_HAT_SDA, FRANK_AUDIO_HAT_SCL)) printf("PCM5122: no answer on I2C\n");
        return;
    }
#endif
    i2s_cfg.data_pin = FRANK_AUDIO_I2S_DATA;
#if FRANK_AUDIO_I2S_LRCK + 1 == FRANK_AUDIO_I2S_BCLK
    i2s_cfg.clock_pin_base = FRANK_AUDIO_I2S_LRCK; /* LRCK below BCLK (OL) */
    i2s_cfg.clk_swapped = true;
#else
    i2s_cfg.clock_pin_base = FRANK_AUDIO_I2S_BCLK; /* LRCK above it */
#endif
#if FRANK_AUDIO_I2S_DAC_ES8311
    /* MCLK at 256 fs on its GPOUT pin, the I2S clock the same divider times
     * four: the two cannot drift (frank-sdk frank_audio.c) */
    const uint32_t sys = clock_get_hz(clk_sys), rate = UP * RATE;
    const uint32_t mdiv = (sys + 128u * rate) / (256u * rate);
    clock_gpio_init(FRANK_AUDIO_I2S_MCLK, CLOCKS_CLK_GPOUT0_CTRL_AUXSRC_VALUE_CLK_SYS, (float)mdiv);
    i2s_cfg.clkdiv = (mdiv * 4u) << 8;
#endif
    i2s_cfg.pio = PIO_INSTANCE(FRANK_PIO_I2S);
    i2s_cfg.dma_trans_count = 256; /* 2.9 ms: 64 of the mix's frames (the codecs: 128) */
    i2s_cfg.volume = 0;
    i2s_init(&i2s_cfg);
    i2s_set_fill_callback(i2s_fill);
    i2s_start();
#if FRANK_AUDIO_I2S_DAC_ES8311
    sleep_ms(5); /* the clocks running before the codec is told what it gets */
    if (!es8311_init(FRANK_I2C_SDA, FRANK_I2C_SCL)) printf("ES8311: no answer on I2C\n");
#endif
#if FRANK_AUDIO_I2S_DAC_TLV320DAC3100
#ifdef FRANK_AUDIO_I2S_RESET
    gpio_init(FRANK_AUDIO_I2S_RESET); /* the codec's reset line: high to run */
    gpio_set_dir(FRANK_AUDIO_I2S_RESET, GPIO_OUT);
    gpio_put(FRANK_AUDIO_I2S_RESET, 1);
#endif
    sleep_ms(20); /* the codec's PLL locks to BCLK: set it up once the clocks run */
    if (!tlv320_init_route(FRANK_I2C_SDA, FRANK_I2C_SCL, TLV320_HEADPHONES | TLV320_SPEAKER))
        printf("TLV320: no answer on I2C\n");
#endif
}
static void i2s_on_core1(void *arg) {
    (void)arg;
    i2s_bring_up_here();
}
static void i2s_bring_up(void) {
    if (i2s_up) return;
    i2s_up = true;
    extern void dx_core1_run(void (*fn)(void *), void *arg);
    extern void dx_core1_wait(void);
    dx_core1_run(i2s_on_core1, NULL);
    dx_core1_wait();
}
#else
static void i2s_bring_up(void) {}
#endif

static void start_output(void) {
    copied_frame = play_frame;   /* the packets' 44.1 kHz: dx_board_main.c, before the scan-out starts */
    add_repeating_timer_us(-HDMI_COPY_US, hdmi_copy, NULL, &copy_timer);
#if DX_VIDEO_PIO
    hdmi_pio_set_audio_source(hdmi_source);
#else
    hstx_di_queue_set_audio_source(hdmi_source);
#endif
    if (out == DX_AUDIO_OUT_I2S) i2s_bring_up();
}

/* The flash cache writes with interrupts off, up to 45 ms an erase, longer
 * than the I2S driver's two buffers: its IRQ is late and the DMA plays its
 * buffers again. Silent ones from here (dx_fcache.c, around its writes);
 * the sound comes back with the IRQ's next fill after them. */
void dx_audio_flash_quiet(bool quiet) {
#if DX_HAS_I2S
    if (!i2s_up || out != DX_AUDIO_OUT_I2S) return;
    i2s_mute = quiet;
    __dmb();
    if (quiet) {
        /* a fill on core 1 may be reading the ring in PSRAM: done first */
        const uint32_t t0 = time_us_32();
        while (i2s_in_fill && time_us_32() - t0 < 2000) tight_loop_contents();
        i2s_silence();
    }
#else
    (void)quiet;
#endif
}

/* HDMI or the I2S DAC from now on: the new one goes on from where the old
 * one was (play_frame) */
void dx_audio_set_output(int o) {
    o = o == DX_AUDIO_OUT_I2S && DX_HAS_I2S ? DX_AUDIO_OUT_I2S : DX_AUDIO_OUT_HDMI;
    if (started && o == DX_AUDIO_OUT_I2S) i2s_bring_up();
    copied_frame = play_frame;
    __dmb();
    out = o;
    /* the HDMI link only while the sound goes to it, else plain DVI, which
     * every monitor shows (frank-sdk; DEL at power-on keeps it DVI) */
    frank_video_set_dvi(o != DX_AUDIO_OUT_HDMI);
}

int dx_audio_output(void) { return out; }

void dx_audio_start(void) {
    if (started) return;
    started = true;
    frank_video_set_dvi(out != DX_AUDIO_OUT_HDMI);
    mixed_frame = play_frame;
    start_output();
}

/* "audio": where the output stands */
void dx_audio_report(void) {
    extern int dx_aulib_active(void);
    extern void dx_aulib_stats(unsigned *plays, unsigned *fails, unsigned *max_active);
    unsigned plays, fails, max_active;
    dx_aulib_stats(&plays, &fails, &max_active);
    printf("AUDIO started %d play %lu mixed %lu ahead %ld streams %d (max %u since) plays %u failed %u\n", started,
           (unsigned long)play_frame, (unsigned long)mixed_frame, (long)(int32_t)(mixed_frame - play_frame),
           dx_aulib_active(), max_active, plays, fails);
}

/* "tone HZ" (0: off): a sine instead of the game's mix, to check the
 * output's pitch and level end to end */
static uint32_t tone_step, tone_phase;
void dx_audio_tone(int hz) { tone_step = hz > 0 ? (uint32_t)((uint64_t)hz * 4294967296ull / RATE) : 0; }

/* mix up to AHEAD frames past the playback position (core 1, or the game
 * thread) */
void dx_audio_pump(void) {
    if (!started) return;
    uint32_t p = play_frame;
    if ((int32_t)(mixed_frame - p) < 0) mixed_frame = p; /* ran dry: from now on */
    int16_t buf[2 * 256];
    while ((int32_t)(p + AHEAD - mixed_frame) > 0) {
        uint32_t n = p + AHEAD - mixed_frame;
        if (n > 256) n = 256;
        dx_aulib_mix(buf, (int)n);
        if (tone_step) {
            for (uint32_t i = 0; i < n; i++) {
                /* a parabola approximation of sin: no tables, no libm */
                int32_t x = (int32_t)(tone_phase >> 16) - 32768; /* -32768..32767 = -pi..pi */
                int32_t y = (int32_t)((int64_t)x * (32768 - (x < 0 ? -x : x)) >> 15) * 4;
                y = (int32_t)((int64_t)y * (25395 + (7373 * (y < 0 ? -y : y) >> 15)) >> 15); /* refined: 0.775 y + 0.225 y|y| */
                buf[2 * i] = buf[2 * i + 1] = (int16_t)(y / 4);
                tone_phase += tone_step;
            }
        }
        for (uint32_t i = 0; i < n; i++)
            ring[(mixed_frame + i) & (RING - 1)] = (uint16_t)buf[2 * i] | (uint32_t)(uint16_t)buf[2 * i + 1] << 16;
        __dmb();
        mixed_frame += n;
    }
}

/* core 0, every frame and in waits: the mix if core 1 does not do it, the
 * streams read from files, the engine's callbacks (src/aulib) */
static volatile bool on_core1;
void dx_audio_use_core1(bool on) { on_core1 = on; }
bool __not_in_flash_func(dx_audio_on_core1)(void) { return on_core1 && started; } /* core 1 asks: SRAM code */

void dx_audio_service(void) {
    if (!dx_audio_on_core1()) dx_audio_pump();
    dx_aulib_service();
}
