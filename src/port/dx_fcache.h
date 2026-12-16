/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * The flash asset cache: converted sprites and tiles written to flash once
 * and used in place (XIP), so the 8 MB of PSRAM holds only what changes.
 * The board's dx_fcache.c; the host build emulates it in RAM.
 */

#ifndef DX_FCACHE_H
#define DX_FCACHE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The cached copy of KEY (size in *size), or NULL. It is in use from now
 * on, until free()/delete of the pointer (dx_fcache_release). */
const void *dx_fcache_get(const char *key, uint32_t *size);
/* Writes DATA under KEY; the flash copy (in use), or NULL when it does not
 * fit (the caller keeps its RAM copy). */
const void *dx_fcache_put(const char *key, const void *data, uint32_t size);
/* An entry written in pieces, for data too big to hold in RAM at once:
 * begin with an upper bound of the size, write the pieces, patch bytes of
 * the first sector (offset from the data start, < 4000) if needed, finish.
 * Only one at a time; abort drops it. */
/* a level starts loading: its rings written from their start (diablo.cpp) */
void dx_fcache_level_start(void);
bool dx_fcache_begin(const char *key, uint32_t max_size);
bool dx_fcache_write(const void *data, uint32_t size);
void dx_fcache_patch(uint32_t offset, const void *data, uint32_t size);
const void *dx_fcache_finish(uint32_t *size);
void dx_fcache_abort(void);
/* p is inside the cache (free() and delete must leave it alone) */
bool dx_fcache_owns(const void *p);
void dx_fcache_release(const void *p);
/* at boot: reads the index; game_id tells apart the MPQs (their size) */
void dx_fcache_init(uint32_t game_id);
void dx_fcache_report(void);
void dx_fcache_kb(uint32_t *stored, uint32_t *total);
/* "fcache wipe": forget every entry (they are rewritten as needed) */
void dx_fcache_wipe(void);

#ifdef __cplusplus
}
#endif

#endif /* DX_FCACHE_H */
