/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Files over the USB CDC console (tools/console.py get / put), raw bytes
 * straight to the console (stdio, no CR/LF translation: pico's stdio_usb, or
 * frank-sdk's usb_console on the PIO-USB boards); "xget" / "xput",
 * as frank-sdk's own get / put (hex lines, a byte at a time) have the plain names:
 *   xget PATH       -> "FILE <size>\n", <size> raw bytes, "END <crc32>\n"
 *   xput PATH SIZE  -> "READY\n", the host sends SIZE raw bytes,
 *                      -> "OK <crc32>\n" (or "ERR ...\n")
 * The SD card is FatFs: paths are as FatFs sees them ("/diablo/x").
 */

#include "cdc_xfer.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ff.h"
#include "pico/stdio/driver.h"
#include "pico/stdlib.h"
#include "hardware/watchdog.h"

static uint32_t crc_table[256] __attribute__((section(".psram_bss")));

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
    crc = ~crc;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static void raw_out(const void *buf, int len) { stdio_put_string((const char *)buf, len, false, false); }

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    char line[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    raw_out(line, n < (int)sizeof(line) ? n : (int)sizeof(line) - 1);
}

static uint8_t buf[8192] __attribute__((section(".psram_bss"))); /* SRAM is short */

int cdc_xfer_get(const char *path) {
    static FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) {
        say("ERR open %s\n", path);
        return -1;
    }
    uint32_t size = (uint32_t)f_size(&f), crc = 0, sent = 0;
    say("FILE %lu\n", (unsigned long)size);
    while (sent < size) {
        UINT got = 0;
        if (f_read(&f, buf, sizeof(buf), &got) != FR_OK || !got) break;
        crc = crc32_update(crc, buf, got);
        raw_out(buf, (int)got);
        watchdog_update();
        sent += got;
    }
    f_close(&f);
    if (sent < size) {
        /* pad so the host's byte count stays in step, then report */
        memset(buf, 0, sizeof(buf));
        while (sent < size) {
            uint32_t n = size - sent < sizeof(buf) ? size - sent : sizeof(buf);
            raw_out(buf, (int)n);
            sent += n;
        }
        say("\nERR read\n");
        return -1;
    }
    say("END %08lx\n", (unsigned long)crc);
    return 0;
}

int cdc_xfer_put(const char *path, uint32_t size) {
    static FIL f;
    if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
        say("ERR create %s\n", path);
        return -1;
    }
    say("READY\n");
    uint32_t got = 0, crc = 0;
    uint64_t last = time_us_64();
    int err = 0;
    while (got < size) {
        uint32_t want = size - got < sizeof(buf) ? size - got : sizeof(buf);
        watchdog_update();
        int n = stdio_get_until((char *)buf, (int)want, make_timeout_time_us(1000));
        if (n <= 0) {
            if (time_us_64() - last > 5000000) break; /* the host went away */
            continue;
        }
        last = time_us_64();
        crc = crc32_update(crc, buf, (size_t)n);
        UINT wr = 0;
        if (!err && (f_write(&f, buf, (UINT)n, &wr) != FR_OK || wr != (UINT)n)) err = 1;
        got += (uint32_t)n;
    }
    f_close(&f);
    if (got < size)
        say("ERR timeout at %lu\n", (unsigned long)got);
    else if (err)
        say("ERR write\n");
    else
        say("OK %08lx\n", (unsigned long)crc);
    return (got < size || err) ? -1 : 0;
}

/* "xget PATH" / "xput PATH SIZE" / "ls PATH"; returns 1 if the line was one */
int cdc_xfer_command(const char *line) {
    char path[128];
    unsigned long size;
    if (sscanf(line, "xget %127s", path) == 1) {
        cdc_xfer_get(path);
        return 1;
    }
    if (sscanf(line, "xput %127s %lu", path, &size) == 2) {
        cdc_xfer_put(path, (uint32_t)size);
        return 1;
    }
    if (sscanf(line, "ls %127s", path) == 1) {
        FFDIR dir;
        FILINFO fi;
        if (f_opendir(&dir, path) != FR_OK) {
            printf("ERR no %s\n", path);
            return 1;
        }
        while (f_readdir(&dir, &fi) == FR_OK && fi.fname[0])
            printf("%c %10lu %s\n", (fi.fattrib & AM_DIR) ? 'd' : '-', (unsigned long)fi.fsize, fi.fname);
        f_closedir(&dir);
        printf("OK\n");
        return 1;
    }
    if (sscanf(line, "mkdir %127s", path) == 1) {
        FRESULT r = f_mkdir(path);
        printf(r == FR_OK || r == FR_EXIST ? "OK\n" : "ERR %d\n", r);
        return 1;
    }
    return 0;
}

/* the 8-bit screen and its palette: "FRAME <w> <h>\n", 256 x RGB, w * h
 * indices, "END <crc32>\n" (crc of the palette and the pixels) */
int cdc_xfer_send_frame(const uint8_t *fb, const uint8_t (*pal)[4], int w, int h) {
    uint8_t rgb[768];
    for (int i = 0; i < 256; i++) memcpy(rgb + 3 * i, pal[i], 3);
    say("FRAME %d %d\n", w, h);
    uint32_t crc = crc32_update(0, rgb, sizeof(rgb));
    raw_out(rgb, sizeof(rgb));
    watchdog_update();
    for (int y = 0; y < h; y++) {
        crc = crc32_update(crc, fb + y * w, (size_t)w);
        raw_out(fb + y * w, w);
    }
    say("END %08lx\n", (unsigned long)crc);
    return 0;
}
