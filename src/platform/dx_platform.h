/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* The RP2350 side of the port. */

#ifndef DX_PLATFORM_H
#define DX_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* dx_malloc.c */
void dx_heap_init(void);
void dx_heap_report(void);
size_t dx_heap_psram_free(void);
void *dx_sram_malloc(size_t n);
/* the long-lived sprites' PSRAM arena (dx_malloc.c); NULL when full */
void *dx_persist_malloc(size_t n);
void dx_free(void *p);

#ifdef __cplusplus
}
#endif

#endif /* DX_PLATFORM_H */
