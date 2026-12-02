/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Files built into the firmware, under /rom/ (tools/mkromfs.py). */

#ifndef DX_ROMFS_H
#define DX_ROMFS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DX_ROMFS_PREFIX "/rom/assets/"

static inline bool dx_romfs_is_rom(const char *path) {
    return path[0] == '/' && path[1] == 'r' && path[2] == 'o' && path[3] == 'm' && (path[4] == '/' || !path[4]);
}
/* path: "/rom/assets/fonts/12-00.clx" */
bool dx_romfs_find(const char *path, const uint8_t **data, uint32_t *size);
bool dx_romfs_is_dir(const char *path);
unsigned dx_romfs_count(void);

#ifdef __cplusplus
}
#endif

#endif /* DX_ROMFS_H */
