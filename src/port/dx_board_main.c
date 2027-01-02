/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The firmware: board bring-up, then the engine.
 *   core 0: the game (logic, drawing, SD card, USB host, the mixer);
 *   core 1: HDMI (the HSTX or PIO DMA IRQ: scanout and the audio data islands).
 *
 * SD card: /diablo/DIABDAT.MPQ or /diablo/spawn.mpq; diablo.ini and the
 * saves go there too; /diablo/args.txt holds extra engine options (one
 * line, e.g. "--demo 0 --timedemo").
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dx_audio.h"
#include "dx_settings.h"
#include "dx_fcache.h"
#include "dx_main.h"
#include "dx_platform.h"
#include "dx_romfs.h"
#include "dx_video.h"
#include "dx_welcome.h"
#include "ff.h"
#include "hardware/clocks.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/scb.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#if DX_VIDEO_PIO
#include "hdmi_pio.h"
#else
#include "psx_video.h"
#endif
#include "frank/platform.h"

#define BASEDIR "/diablo/"
#define MAX_ARGS 16

/* in SRAM: while the flash is written (dx_fcache.c) core 1 must not fetch
 * from it, between two HDMI interrupts included. Between them it draws the
 * part of the view core 0 hands it (dx_core1_run). */
extern void dx_core1_loop(void);
extern void dx_pointer_init(void); /* plat_frank.c: the pointer from the USB interrupt */
static void __not_in_flash_func(core1_main)(void) {
    psxv_start();
    dx_core1_loop();
}

/* core 0's stack (memmap_diablo.ld: the SRAM's end), painted at boot below the
 * frame main() runs in: "stack" reports the deepest it has been */
#define STACK_PAINT 0xA5A5A5A5u
extern uint32_t __StackBottom[], __StackTop[];
static void __attribute__((noinline)) paint_stack(void) {
    volatile uint32_t *p = __StackBottom;
    const uint32_t *stop = (const uint32_t *)__builtin_frame_address(0) - 64;
    while ((const uint32_t *)p < stop) *p++ = STACK_PAINT;
}

/* The main stack's floor (memmap_diablo.ld: what the SRAM leaves): MSPLIM
 * makes an overflow a fault (CFSR 0x00100000, STKOF) where it used to write
 * over the .bss below. The fault would overflow again in the handler (a
 * lockup, nothing recorded): its entry lifts the limit first, the handler
 * runs on into the 1 KB early heap below the stack and records the crash
 * (frank-sdk's isr_hardfault, "boot: after a HardFault" at the next start). */
extern void isr_hardfault(void);
static void __attribute__((naked, used)) stack_guard_hardfault(void) {
    __asm volatile("movs r0, #0\n"
                   "msr msplim, r0\n"
                   "b isr_hardfault\n");
}
static void stack_guard(void) {
    uint32_t *vt = (uint32_t *)scb_hw->vtor;
    if (((uintptr_t)vt >> 28) != 2) return; /* the vector table in flash: no limit */
    vt[3] = (uint32_t)(uintptr_t)stack_guard_hardfault; /* HardFault (thumb bit from the address) */
    __asm volatile("dsb\nisb\nmsr msplim, %0" : : "r"(__StackBottom));
}

/* "stackfault": 1 KB a call until the limit */
int __attribute__((noinline)) dx_stack_eat(int n) {
    volatile uint8_t buf[1024];
    buf[0] = (uint8_t)n;
    return n > 0 ? dx_stack_eat(n - 1) + buf[0] : 0;
}

/* "stack": core 1's stack used at most (frank-sdk's, FRANK_CORE1_STACK: the
 * engine's drawing needs more than the SDK's 2 KB), and core 0's */
void dx_core1_stack_report(void) {
    printf("STACK core 1: %u of %u bytes used at most\n", frank_core1_stack_used(), (unsigned)FRANK_CORE1_STACK);
    const uint32_t *p = __StackBottom;
    while (p < __StackTop && *p == STACK_PAINT) p++;
    printf("STACK core 0: %u of %u bytes used at most\n", (unsigned)((uintptr_t)__StackTop - (uintptr_t)p),
           (unsigned)((uintptr_t)__StackTop - (uintptr_t)__StackBottom));
}

/* a line of the boot log: on the console and the welcome screen's panel */
static void say(int colour, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(int colour, const char *fmt, ...) {
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fputs(buf, stdout);
    welcome_log(colour, buf);
}

static void boot_cmd(const char *line) {
#if DX_CONSOLE_USB
    extern int cdc_xfer_command(const char *line);
    if (cdc_xfer_command(line)) return;
    if (!strncmp(line, "shot", 4)) {   /* the welcome, exactly */
        welcome_shot();
        return;
    }
#endif
    printf("ERR %s (the game is not running yet)\n", line);
}

static bool game_data_present(void) {
    FILINFO fi;
    return f_stat(BASEDIR "DIABDAT.MPQ", &fi) == FR_OK || f_stat(BASEDIR "diabdat.mpq", &fi) == FR_OK ||
           f_stat(BASEDIR "spawn.mpq", &fi) == FR_OK;
}

/* the card and the game on it, an error screen until both are there */
static void wait_for_data(void) {
    for (;;) {
        const bool card = platform_mount_sd() == FR_OK;
        if (card && game_data_present()) break;
        if (!card) {
            welcome_error("NO SD CARD", "Insert a FAT32 or exFAT microSD card",
                          "with " BASEDIR "DIABDAT.MPQ (or spawn.mpq)");
            printf("waiting for an SD card\n");
        } else {
            welcome_error("NO GAME DATA", "Copy DIABDAT.MPQ from your Diablo CD",
                          "(or the shareware spawn.mpq) to " BASEDIR);
            printf("waiting for " BASEDIR "DIABDAT.MPQ\n");
        }
        for (int i = 0; i < 100; i++) {
            platform_watchdog_feed();
            platform_console_poll(NULL, boot_cmd);
            welcome_tick();
            sleep_ms(10);
        }
    }
    welcome_error_clear();
}

/* argv: the words of /diablo/args.txt */
static int read_args(char **argv) {
    static char text[256];
    int argc = 0;
    FILE *f = fopen(BASEDIR "args.txt", "r");
    if (!f) return 0;
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    for (char *p = strtok(text, " \t\r\n"); p && argc < MAX_ARGS; p = strtok(NULL, " \t\r\n")) argv[argc++] = p;
    return argc;
}

int main(void) {
    paint_stack();
    stack_guard();
    platform_init_clocks();
    extern void dx_console_init(void);
    dx_console_init();
    platform_report_previous_crash();
    extern void dx_heap_oom_report(void);
    dx_heap_oom_report();
    platform_init_psram();

    psxv_init();
#if !DX_VIDEO_PIO /* (hdmi_pio: 640x480, 44.1 kHz sound, from dx_video_init) */
    psxv_set_mode(DX_W, DX_H);
    psxv_set_audio_sample_rate(44100);   /* dx_audio.c: the 22050 Hz mix, each frame twice */
#endif
    dx_video_init();
    frank_launch_core1(core1_main);
    welcome_init();

    printf("frank-diablo %s  (DevilutionX 1.5.5)\n", DX_VERSION);   /* the screen shows it under the logo */
    {
        /* the PSRAM's clock as frank-sdk set it (clk_sys / the QMI divider) */
        const unsigned sys = (unsigned)(clock_get_hz(clk_sys) / 1000000);
        const unsigned div = (qmi_hw->m[1].timing & QMI_M1_TIMING_CLKDIV_BITS) >> QMI_M1_TIMING_CLKDIV_LSB;
        printf("RP2350 %u MHz, PSRAM %u MHz\n", sys, div ? sys / div : 0);   /* the screen's footer shows them */
        say(WELCOME_TEXT, "DevilutionX 1.5.5: %u assets in the firmware\n", dx_romfs_count());
    }
    platform_init_usb();   /* frank-sdk's input: the USB host (USB_HID builds), PS/2 */
    wait_for_data();
    say(WELCOME_TEXT, "SD card: game data found\n");
    {
        /* the game's own logo from its MPQ, on the welcome from here */
        FILINFO fi;
        static const char *const mpqs[] = {BASEDIR "DIABDAT.MPQ", BASEDIR "diabdat.mpq", BASEDIR "spawn.mpq"};
        for (unsigned i = 0; i < sizeof(mpqs) / sizeof(mpqs[0]); i++)
            if (f_stat(mpqs[i], &fi) == FR_OK) {
                welcome_logo(mpqs[i]);
                break;
            }
    }
    dx_heap_report();

    {
        FILINFO fi;
        uint32_t id = 0;
        if (f_stat(BASEDIR "DIABDAT.MPQ", &fi) == FR_OK || f_stat(BASEDIR "spawn.mpq", &fi) == FR_OK)
            id = (uint32_t)fi.fsize;
        dx_fcache_init(id);
        uint32_t stored, total;
        dx_fcache_kb(&stored, &total);
        say(WELCOME_TEXT, "Flash cache: %lu of %lu KB filled\n", (unsigned long)stored, (unsigned long)total);
    }

    dx_settings_load(); /* /diablo/frank.cfg: the sound output, the mouse */
    dx_audio_start();
    dx_audio_use_core1(true); /* the mix on core 1, between its scan-out lines */

#if FRANK_USB_HOST
    dx_pointer_init();
    {
        /* a Logitech receiver on a hub sends one report, drops off the bus and
         * comes back: with the host polled only from the game loop it is never
         * enumerated again and the keyboard is dead (frank-sdk
         * docs/gotchas/usb-receiver-reconnect-at-boot.md). The host polled
         * without pause for 3 s first. */
        const uint32_t t0 = time_us_32();
        while (time_us_32() - t0 < 3000000u) {
            platform_usb_poll();
            platform_watchdog_feed();
            busy_wait_us(200);
        }
    }
#endif
    char *argv[MAX_ARGS];
    int argc = read_args(argv);
    for (int i = 0; i < argc; i++) say(WELCOME_DIM, "  arg %s\n", argv[i]);
    say(WELCOME_GOLD, "Starting Diablo...\n");
    /* the welcome stays 6 s from the logo on, burning (the console answered
     * meanwhile);
     * then the game's own screens */
    while (welcome_shown_ms() < 6000) {
        platform_watchdog_feed();
        platform_console_poll(NULL, boot_cmd);
        welcome_tick();
    }
    welcome_end();
    int r = dx_game_main(BASEDIR, DX_ROMFS_PREFIX, argc, argv);
    printf("the game returned %d\n", r);
    platform_reboot(false);
}
