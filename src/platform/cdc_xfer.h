/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Files over the USB CDC console (USB_HID=OFF builds), see cdc_xfer.c. */

#ifndef CDC_XFER_H
#define CDC_XFER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int cdc_xfer_get(const char *path);
int cdc_xfer_put(const char *path, uint32_t size);
/* "xget PATH", "xput PATH SIZE", "ls PATH", "mkdir PATH": 1 if handled */
int cdc_xfer_command(const char *line);

#ifdef __cplusplus
}
#endif

#endif /* CDC_XFER_H */
