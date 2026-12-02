/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The image of devilutionX's own assets (fonts, UI art, loading screens:
 * tools/mkromfs.py), linked into the firmware (dx_romfs_blob.S) and read
 * in place from flash. Lookups are a binary search on the sorted names.
 */

#include "dx_romfs.h"

#include <string.h>

extern const uint8_t dx_romfs_image[];

typedef struct {
    uint32_t name, data, size;
} entry_t;

static inline uint32_t count(void) {
    return memcmp(dx_romfs_image, "DXRF", 4) ? 0 : *(const uint32_t *)(dx_romfs_image + 4);
}

static inline const entry_t *entries(void) { return (const entry_t *)(dx_romfs_image + 8); }

unsigned dx_romfs_count(void) { return count(); }

/* "/rom/assets/x" -> "x" (NULL: not under the asset folder) */
static const char *rel(const char *path) {
    static const size_t n = sizeof(DX_ROMFS_PREFIX) - 1;
    if (strncmp(path, DX_ROMFS_PREFIX, n)) return NULL;
    path += n;
    while (*path == '/') path++;
    return path;
}

/* case-insensitive with '\\' == '/': the engine asks for "ui_art\\x.pcx" */
static int cmp(const char *a, const char *b) {
    for (;; a++, b++) {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x == '\\') x = '/';
        if (y == '\\') y = '/';
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y || !x) return x - y;
    }
}

bool dx_romfs_find(const char *path, const uint8_t **data, uint32_t *size) {
    const char *r = rel(path);
    if (!r) return false;
    const entry_t *e = entries();
    int lo = 0, hi = (int)count() - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int c = cmp(r, (const char *)dx_romfs_image + e[mid].name);
        if (!c) {
            *data = dx_romfs_image + e[mid].data;
            *size = e[mid].size;
            return true;
        }
        if (c < 0)
            hi = mid - 1;
        else
            lo = mid + 1;
    }
    return false;
}

bool dx_romfs_is_dir(const char *path) {
    if (!strcmp(path, "/rom") || !strcmp(path, "/rom/")) return true;
    const char *r = rel(path);
    if (!r) return !strncmp(path, "/rom/assets", 11) && (!path[11] || path[11] == '/');
    size_t n = strlen(r);
    if (!n) return true;
    const entry_t *e = entries();
    for (uint32_t i = 0; i < count(); i++) {
        const char *name = (const char *)dx_romfs_image + e[i].name;
        if (!strncmp(name, r, n) && name[n] == '/') return true;
    }
    return false;
}
