/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The board's side of the port, on frank-sdk: its constructor brings the
 * voltage, the flash timing, the clock and the PSRAM up (once, at the final
 * clock) and copies and zeroes the PSRAM sections before any C++
 * constructor; its boot guard, crash capture, watchdog, console protocol
 * ("~BOOT~", "~RST~", "~VERB~", "~PROF~", "~C line~"), reboot, microSD and
 * USB input are what these calls are now. The names are the port's own, so
 * the rest of it is unchanged.
 */

#include "platform.h"

#include <stdio.h>

#include "frank/input.h"
#include "frank/platform.h"
#include "frank/psram.h"
#include "frank/storage.h"
#include "hardware/clocks.h"

void __attribute__((noreturn)) platform_reboot(bool bootsel) {
    printf("REBOOT%s from %p on core %u\n", bootsel ? " (BOOTSEL)" : "", __builtin_return_address(0), get_core_num());
    frank_reboot_clean(bootsel);
}

/* the game thread polls the console (platform_console_poll); "~C line~"
 * lines that are not frank-sdk's own commands go to its on_cmd */
volatile bool platform_uart_scripted;

uint32_t platform_init_clocks(void) {
    frank_init("frank-diablo", DX_VERSION);
    return clock_get_hz(clk_sys);
}

/* frank_init() reported the PSRAM (and the previous boot's crash) */
unsigned platform_init_psram(void) { return frank_psram_cs(); }
void platform_report_previous_crash(void) {}

void platform_boot_ok(void) { frank_boot_ok(); }
void platform_watchdog_feed(void) { frank_watchdog_feed(); }

void platform_init_usb(void) { frank_input_init(); }
extern void dx_settings_dvi_check(void);   /* src/port/dx_settings.c */
void platform_usb_poll(void) {
    frank_input_poll();
    dx_settings_dvi_check();   /* DEL at power-on: the sound off HDMI */
}

int platform_mount_sd(void) { return frank_sd_mount(); }

void platform_cyccnt_enable(void) { frank_cyccnt_enable(); }

int platform_console_poll(void (*on_char)(int ch), void (*on_cmd)(const char *line)) {
    const int last = frank_console_poll(on_char, on_cmd);
    if (frank_scripted) platform_uart_scripted = true;   /* a "~C" command came: letters stop being keys */
    return last;
}
