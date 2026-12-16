/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The flash asset cache (dx_fcache.h) on the board: the flash from
 * DX_FCACHE_OFFSET up to DX_FCACHE_END, in 4 KB sectors. The end stays
 * below frank-kickstart's flash (its ZERO_BLOCK, the installed firmware's
 * first sector, at 0xFBF000 and the launcher from 0xFC0000): erased, the
 * board does not boot until reflashed. An entry is a 64-byte
 * header and its data, from the start of a sector:
 *   magic, sequence number, key hash, data size, data crc32, sectors, key
 * The index (in PSRAM) is rebuilt at boot from the headers whose crc holds,
 * so a write cut short is just not there. New entries go after the newest
 * one, round the region like a ring: entries in the way are dropped unless
 * they are in use (their sprites on screen), which are stepped over.
 *
 * Writing the flash (as frank-quake2's q2_assets_flash.c): the flash and
 * the PSRAM share the QSPI bus, so during an erase or a program neither can
 * be read. The operation runs from SRAM with this core's interrupts off;
 * core 1 goes on with the HDMI interrupt, whose code and data are all in
 * SRAM. The data goes through a 4 KB SRAM buffer (the source is usually in
 * PSRAM). The XIP cache is cleaned first (the ROM flushes it, PSRAM lines
 * included), and the flash timing put back after (the ROM restores the
 * boot one).
 */

#include "dx_fcache.h"
#include "dx_audio.h"
#include "frank/input.h"
#include "dx_video.h"

extern void dx_frame_begin(void); /* plat_frank.c: the frame's DMA to the PSRAM is over */

#include <stdio.h>
#include <string.h>

#include "hardware/flash.h"
#include "hardware/structs/qmi.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "hardware/xip_cache.h"
#include "pico/stdlib.h"

#ifndef DX_FCACHE_OFFSET
#define DX_FCACHE_OFFSET 0x600000
#endif
#ifndef DX_FCACHE_END
#define DX_FCACHE_END 0xFBF000 /* 16 MB - 260 KB: frank-kickstart above */
#endif
#define SECTOR 4096u
#define NSECT ((DX_FCACHE_END - DX_FCACHE_OFFSET) / SECTOR)
/* a 64 KB block erase (erase_sectors) is on a 64 KB boundary of the flash
 * only if the cache starts on one; one that would reach past the end is
 * done in 4 KB sectors */
_Static_assert(DX_FCACHE_OFFSET % 0x10000u == 0, "DX_FCACHE_OFFSET must be 64 KB aligned");
_Static_assert(DX_FCACHE_END % SECTOR == 0, "DX_FCACHE_END must be 4 KB aligned");
_Static_assert(DX_FCACHE_END > DX_FCACHE_OFFSET && DX_FCACHE_END <= (16u << 20), "DX_FCACHE_END out of range");
_Static_assert(NSECT <= 0xFFFFu, "sector numbers are 16-bit (entry_t)");
#define MAGIC 0x31465844u /* "DXF1" */
#define HDR 64u
#define MAX_ENTRIES 1024
#define KEYLEN 40
#define VERIFY_MAX (256u << 10) /* dx_fcache_get checks the crc up to this size */

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint32_t hash;
    uint32_t size;
    uint32_t crc;
    uint32_t sectors;
    char key[KEYLEN];
} hdr_t;
_Static_assert(sizeof(hdr_t) == HDR, "header size");

typedef struct {
    uint16_t first, nsect;
    uint32_t hash;
    uint32_t seq;
    uint16_t live; /* owners of the data right now */
} entry_t;

static entry_t index_[MAX_ENTRIES] __attribute__((section(".psram_bss")));
static int nentries;
static uint32_t next_seq = 1;

/* Two rings: what a level needs (monster sets, its tiles, objects, monster
 * sounds: all dropped when the level changes, so a new level finds the
 * ring empty and its sets contiguous) and what stays (the player, the UI,
 * missiles, sounds). Mixed in one ring, the long-lived entries were left
 * scattered and the big sets of level 16 found no room. */
#define ZONE_SPLIT 768u /* sectors of the persistent ring: 3 MB (2.7 MB used in town) */
typedef struct {
    uint32_t start, end, head; /* sectors; head: after the newest entry */
} zone_t;
/* ring 1's small entries (under 64 KB: a level's monster sounds, objects)
 * have their own ring at its end, so they do not split the room the big
 * monster sets need (level 16: Diablo's alone is 3.4 MB) */
#define SMALL_SECTORS 256u /* 1 MB */
#define SMALL_ENTRY 16u    /* sectors: 64 KB */
/* ring 1 must hold a level's biggest set (level 16: 3.4 MB) with room
 * to spare */
_Static_assert(NSECT >= ZONE_SPLIT + SMALL_SECTORS + 1024u, "the cache is too small for its rings");
static zone_t zones[3] = {{0, ZONE_SPLIT, 0}, {ZONE_SPLIT, NSECT - SMALL_SECTORS, ZONE_SPLIT},
                          {NSECT - SMALL_SECTORS, NSECT, NSECT - SMALL_SECTORS}};

static int zone_of_key(const char *key) {
    static const char *const level_keys[] = {"mon2:", "file:levels", "cel:objects", "snd:monsters", "cel:levels"};
    for (unsigned i = 0; i < sizeof(level_keys) / sizeof(level_keys[0]); i++)
        if (!strncmp(key, level_keys[i], strlen(level_keys[i]))) return 1;
    return 0;
}
static int zone_of_sector(uint32_t s) { return s >= NSECT - SMALL_SECTORS ? 2 : s >= ZONE_SPLIT; }
/* the ring for an entry of n sectors */
static int zone_for(const char *key, uint32_t n) {
    int z = zone_of_key(key);
    return (z == 1 && n < SMALL_ENTRY) ? 2 : z;
}
/* the rings an entry may be found in: level entries in 1 or 2 */
static bool zone_ok(const char *key, uint32_t s) {
    int k = zone_of_key(key), z = zone_of_sector(s);
    return k == 0 ? z == 0 : z != 0;
}
static uint32_t game;
static bool ready;
bool dx_fcache_verbose; /* "fcache verbose": a line for every entry written */
static uint8_t stage[SECTOR] __attribute__((aligned(4))); /* SRAM: the flash write source */

static inline const uint8_t *sector_ptr(uint32_t s) {
    return (const uint8_t *)(XIP_BASE + DX_FCACHE_OFFSET + s * SECTOR);
}

static uint32_t crc_table[256] __attribute__((section(".psram_bss")));
static uint32_t crc32(const uint8_t *p, uint32_t n) {
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
    uint32_t crc = ~0u;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static uint32_t key_hash(const char *key) {
    uint32_t h = 2166136261u ^ game;
    for (; *key; key++) h = (h ^ (uint8_t)*key) * 16777619u;
    return h ? h : 1;
}

/* ---- flash operations (from frank-quake2) ---- */

extern void dx_audio_hold(bool hold); /* plat_frank.c */

static void __no_inline_not_in_flash_func(flash_op)(uint32_t offs, const uint8_t *data, uint32_t size) {
    /* never outside the cache: the firmware below, frank-kickstart above */
    if (offs < DX_FCACHE_OFFSET || size > DX_FCACHE_END - offs) {
        printf("fcache: flash %s at 0x%lx (%lu bytes) refused: outside the cache\n", data ? "write" : "erase",
               (unsigned long)offs, (unsigned long)size);
        return;
    }
    uint32_t timing = qmi_hw->m[0].timing, rcmd = qmi_hw->m[0].rcmd, rfmt = qmi_hw->m[0].rfmt;
    /* interrupts off; with PIO-USB (FN) its SOFs go on meanwhile from SRAM:
     * the keyboard and mouse stay connected through an erase (frank-sdk) */
    uint32_t s = frank_input_flash_begin();
    if (data)
        flash_range_program(offs, data, size);
    else
        flash_range_erase(offs, size);
    qmi_hw->m[0].timing = timing;
    qmi_hw->m[0].rcmd = rcmd;
    qmi_hw->m[0].rfmt = rfmt;
    __dsb();
    __isb();
    frank_input_flash_end(s);
}

/* sectors known to be erased (all 0xFF) since a block erase */
static uint8_t erased_map[(NSECT + 7) / 8] __attribute__((section(".psram_bss")));
static inline bool is_erased(uint32_t s) { return erased_map[s >> 3] & (1u << (s & 7)); }
static inline void set_erased(uint32_t s, bool on) {
    if (on)
        erased_map[s >> 3] |= (uint8_t)(1u << (s & 7));
    else
        erased_map[s >> 3] &= (uint8_t) ~(1u << (s & 7));
}

/* the entry being written in pieces (dx_fcache_begin): its sectors are not
 * in the index until it is finished, but must stay out of every other
 * placement and erase meanwhile */
static struct {
    bool open;
    uint32_t at, nmax;     /* the reserved sectors */
    uint32_t written;      /* data bytes so far */
    uint32_t crc;          /* running crc32 of the data */
    char key[KEYLEN];
} w;
static inline bool reserved(uint32_t s) { return w.open && s >= w.at && s < w.at + w.nmax; }

static bool sector_live(uint32_t s);
static void drop_in(uint32_t first, uint32_t n);

/* a 64 KB block erase takes about as long as one 4 KB sector erase: the
 * whole block is erased when nothing else in it is in use (the entries it
 * held drop out of the index, put() checks their headers) */
static void erase_sectors(uint32_t first, uint32_t n) {
    uint32_t end = first + n;
    dx_frame_begin();          /* no DMA into the PSRAM either */
    dx_audio_hold(true);       /* core 1 out of the sound mix (flash code, PSRAM) */
    dx_audio_flash_quiet(true); /* the I2S DMA plays silence meanwhile */
    dx_video_hold_psram(true); /* the scan-out leaves the PSRAM meanwhile */
    for (uint32_t s = first; s < end;) {
        if (is_erased(s)) {
            s++;
            continue;
        }
        uint32_t block = s & ~15u;
        bool whole = block + 16 <= NSECT;
        for (uint32_t k = block; whole && k < block + 16; k++)
            if ((k < first || k >= end) && (sector_live(k) || reserved(k))) whole = false;
        xip_cache_clean_all();
        if (whole) {
            flash_op(DX_FCACHE_OFFSET + block * SECTOR, NULL, 0x10000);
            for (uint32_t k = block; k < block + 16; k++) set_erased(k, true);
            /* the entries not in use that the block took a part of: one
             * whose header was outside the block kept it, and was found
             * again with its tail erased or written over (white or garbled
             * sprites) */
            drop_in(block, 16);
            s = block + 16;
        } else {
            flash_op(DX_FCACHE_OFFSET + s * SECTOR, NULL, SECTOR);
            set_erased(s, true);
            s++;
        }
        watchdog_update();
    }
    dx_video_hold_psram(false);
    dx_audio_flash_quiet(false);
    dx_audio_hold(false);
}

static void program_sector(uint32_t s) {
    set_erased(s, false);
    dx_frame_begin();
    dx_audio_hold(true);
    dx_audio_flash_quiet(true);
    dx_video_hold_psram(true);
    xip_cache_clean_all();
    flash_op(DX_FCACHE_OFFSET + s * SECTOR, stage, SECTOR);
    dx_video_hold_psram(false);
    dx_audio_flash_quiet(false);
    dx_audio_hold(false);
}

/* ---- the index ---- */

static void drop(int i) { index_[i] = index_[--nentries]; }

/* drops the entries not in use that overlap sectors [first, first + n) */
static void drop_in(uint32_t first, uint32_t n) {
    for (int i = 0; i < nentries;) {
        entry_t *e = &index_[i];
        if (!e->live && e->first < first + n && (uint32_t)e->first + e->nsect > first)
            drop(i);
        else
            i++;
    }
}

static bool valid_header(uint32_t s, const hdr_t *h) {
    if (h->magic != MAGIC || !h->sectors || h->sectors > NSECT - s) return false;
    if ((uint64_t)h->size + HDR > (uint64_t)h->sectors * SECTOR) return false;
    if (h->key[KEYLEN - 1]) return false;
    return crc32(sector_ptr(s) + HDR, h->size) == h->crc;
}

void dx_fcache_init(uint32_t game_id) {
    game = game_id;
    nentries = 0;
    uint32_t newest = 0, newest_z[3] = {0, 0, 0}, t0 = time_us_32();
    for (uint32_t s = 0; s < NSECT;) {
        const hdr_t *h = (const hdr_t *)sector_ptr(s);
        /* an entry in the other ring (written before the split) is
         * dropped: rewritten where it belongs when next needed */
        if (nentries < MAX_ENTRIES && valid_header(s, h) && zone_ok(h->key, s)) {
            entry_t *e = &index_[nentries++];
            e->first = (uint16_t)s;
            e->nsect = (uint16_t)h->sectors;
            e->hash = h->hash;
            e->seq = h->seq;
            e->live = 0;
            if (h->seq >= newest) newest = h->seq;
            int z = zone_of_sector(s);
            if (h->seq >= newest_z[z]) {
                newest_z[z] = h->seq;
                zones[z].head = s + h->sectors;
            }
            s += h->sectors;
        } else {
            s++;
        }
        if ((s & 255) == 0) watchdog_update();
    }
    next_seq = newest + 1;
    for (int z = 0; z < 3; z++)
        if (zones[z].head >= zones[z].end || zones[z].head < zones[z].start) zones[z].head = zones[z].start;
    ready = true;
    printf("fcache: %d entries, %lu KB free of %lu KB (%lu ms)\n", nentries,
           (unsigned long)(NSECT * SECTOR / 1024), (unsigned long)(NSECT * SECTOR / 1024),
           (unsigned long)((time_us_32() - t0) / 1000));
    dx_fcache_report();
}

/* the KB stored and the cache's size (the welcome's log) */
void dx_fcache_kb(uint32_t *stored, uint32_t *total) {
    uint32_t used = 0;
    for (int i = 0; i < nentries; i++) used += index_[i].nsect;
    *stored = used * SECTOR / 1024;
    *total = NSECT * SECTOR / 1024;
}

void dx_fcache_report(void) {
    uint32_t used = 0, live = 0;
    for (int i = 0; i < nentries; i++) {
        used += index_[i].nsect;
        if (index_[i].live) live += index_[i].nsect;
    }
    printf("fcache: %d entries, %lu KB stored (%lu KB in use) of %lu KB\n", nentries,
           (unsigned long)(used * SECTOR / 1024), (unsigned long)(live * SECTOR / 1024),
           (unsigned long)(NSECT * SECTOR / 1024));
}

/* "fcache list": what is in use, per ring, with the totals */
void dx_fcache_list(void) {
    for (int z = 0; z < 3; z++) {
        uint32_t live = 0;
        for (int i = 0; i < nentries; i++)
            if (index_[i].live && zone_of_sector(index_[i].first) == z) {
                live += index_[i].nsect;
                printf("  ring %d %5lu KB %s\n", z, (unsigned long)(index_[i].nsect * SECTOR / 1024),
                       ((const hdr_t *)sector_ptr(index_[i].first))->key);
            }
        printf("FCACHE ring %d: %lu KB in use of %lu KB\n", z, (unsigned long)(live * SECTOR / 1024),
               (unsigned long)((zones[z].end - zones[z].start) * SECTOR / 1024));
    }
}

/* "fcache verify": every entry's crc checked against its header (an entry
 * damaged in the flash while still in the index); the count of damaged */
int dx_fcache_verify(void) {
    int bad = 0;
    for (int i = 0; i < nentries; i++) {
        watchdog_update();
        const hdr_t *h = (const hdr_t *)sector_ptr(index_[i].first);
        if (h->magic == MAGIC && crc32(sector_ptr(index_[i].first) + HDR, h->size) == h->crc) continue;
        bad++;
        printf("  damaged: %s (%lu KB, %s)\n", h->magic == MAGIC ? h->key : "?", (unsigned long)(index_[i].nsect * SECTOR / 1024),
               index_[i].live ? "in use" : "not in use");
    }
    printf("FCACHE verify: %d of %d entries damaged\n", bad, nentries);
    return bad;
}

void dx_fcache_wipe(void) {
    /* the headers stay in the flash: entries in use keep their data; a
     * new game id hides the rest (the next init does not see them) */
    for (int i = 0; i < nentries;)
        if (!index_[i].live)
            drop(i);
        else
            i++;
}

bool dx_fcache_owns(const void *p) {
    uintptr_t a = (uintptr_t)p;
    return a >= XIP_BASE + DX_FCACHE_OFFSET && a < XIP_BASE + DX_FCACHE_END;
}

static bool sector_live(uint32_t s) {
    for (int i = 0; i < nentries; i++)
        if (index_[i].live && s >= index_[i].first && s < (uint32_t)index_[i].first + index_[i].nsect) return true;
    return false;
}

static int find_containing(const void *p) {
    uint32_t s = (uint32_t)((uintptr_t)p - XIP_BASE - DX_FCACHE_OFFSET) / SECTOR;
    for (int i = 0; i < nentries; i++)
        if (s >= index_[i].first && s < (uint32_t)index_[i].first + index_[i].nsect) return i;
    return -1;
}

void dx_fcache_release(const void *p) {
    int i = find_containing(p);
    if (i >= 0 && index_[i].live) index_[i].live--;
}

const void *dx_fcache_get(const char *key, uint32_t *size) {
    if (!ready) return NULL;
    uint32_t h = key_hash(key);
    for (int i = 0; i < nentries; i++) {
        if (index_[i].hash != h) continue;
        const hdr_t *hd = (const hdr_t *)sector_ptr(index_[i].first);
        if (strncmp(hd->key, key, KEYLEN - 1)) continue;
        /* a small entry (the UI's sprites, fonts, icons) checked again when
         * it is taken: one found damaged is loaded again instead of drawn
         * as garbage */
        if (!index_[i].live && hd->size <= VERIFY_MAX && crc32(sector_ptr(index_[i].first) + HDR, hd->size) != hd->crc) {
            printf("fcache: %s damaged, dropped\n", key);
            drop(i);
            return NULL;
        }
        index_[i].live++;
        if (size) *size = hd->size;
        return sector_ptr(index_[i].first) + HDR;
    }
    return NULL;
}

/* room for n sectors: a start sector, or -1. Drops the entries not in use
 * that are in the way. */
/* Room for n sectors in ring zi: the smallest gap between the entries in
 * use that fits (best fit: the big gaps stay for the big monster sets);
 * among equal gaps the one at or after the head. The entries not in use in
 * the chosen place are dropped. A start sector, or -1. */
static int place(uint32_t n, int zi) {
    zone_t *z = &zones[zi];
    if (n > z->end - z->start) return -1;
    static uint16_t starts[MAX_ENTRIES] __attribute__((section(".psram_bss")));
    static uint16_t ends[MAX_ENTRIES] __attribute__((section(".psram_bss")));
    int m = 0;
    for (int i = 0; i < nentries; i++) {
        entry_t *e = &index_[i];
        if (!e->live || e->first >= z->end || (uint32_t)e->first + e->nsect <= z->start) continue;
        /* insertion by start */
        int k = m++;
        while (k > 0 && starts[k - 1] > e->first) {
            starts[k] = starts[k - 1];
            ends[k] = ends[k - 1];
            k--;
        }
        starts[k] = e->first;
        ends[k] = (uint16_t)(e->first + e->nsect);
    }
    /* the entry being written in pieces, as one in use */
    if (w.open && w.at < z->end && w.at + w.nmax > z->start && m < MAX_ENTRIES) {
        int k = m++;
        while (k > 0 && starts[k - 1] > w.at) {
            starts[k] = starts[k - 1];
            ends[k] = ends[k - 1];
            k--;
        }
        starts[k] = (uint16_t)w.at;
        ends[k] = (uint16_t)(w.at + w.nmax);
    }
    int best = -1;
    uint32_t best_len = 0xFFFFFFFFu;
    uint32_t prev = z->start;
    for (int k = 0; k <= m; k++) {
        uint32_t gap_end = k < m ? starts[k] : z->end;
        if (gap_end > prev && gap_end - prev >= n) {
            uint32_t len = gap_end - prev;
            uint32_t at = prev;
            /* within the gap, start at the head if it is inside */
            if (z->head > prev && z->head + n <= gap_end) at = z->head;
            if (len < best_len) {
                best_len = len;
                best = (int)at;
            }
        }
        if (k < m && ends[k] > prev) prev = ends[k];
    }
    if (best < 0) return -1;
    uint32_t p = (uint32_t)best;
    for (int i = 0; i < nentries;) {
        entry_t *e = &index_[i];
        if (e->first < p + n && (uint32_t)e->first + e->nsect > p)
            drop(i);
        else
            i++;
    }
    return (int)p;
}

static void advance_head(uint32_t at, uint32_t n) {
    zone_t *z = &zones[zone_of_sector(at)];
    z->head = at + n;
    if (z->head >= z->end) z->head = z->start;
}

const void *dx_fcache_put(const char *key, const void *data, uint32_t size) {
    if (!ready || nentries >= MAX_ENTRIES || !size) return NULL;
    uint32_t n = (size + HDR + SECTOR - 1) / SECTOR;
    int at = place(n, zone_for(key, n));
    if (at < 0) return NULL;
    uint32_t t0 = time_us_32();
    erase_sectors((uint32_t)at, n);
    /* entries a block erase took with it */
    for (int i = 0; i < nentries;) {
        entry_t *e = &index_[i];
        if (!e->live && ((const hdr_t *)sector_ptr(e->first))->magic != MAGIC)
            drop(i);
        else
            i++;
    }

    hdr_t h;
    memset(&h, 0, sizeof(h));
    h.magic = MAGIC;
    h.seq = next_seq++;
    h.hash = key_hash(key);
    h.size = size;
    h.crc = crc32((const uint8_t *)data, size);
    h.sectors = n;
    strncpy(h.key, key, KEYLEN - 1);

    const uint8_t *src = (const uint8_t *)data;
    uint32_t left = size;
    for (uint32_t s = 0; s < n; s++) {
        uint32_t room = s ? SECTOR : SECTOR - HDR;
        uint8_t *dst = stage;
        memset(stage, 0xff, SECTOR);
        if (!s) {
            memcpy(stage, &h, HDR);
            dst += HDR;
        }
        uint32_t c = left < room ? left : room;
        memcpy(dst, src, c);
        src += c;
        left -= c;
        program_sector((uint32_t)at + s);
        if ((s & 15) == 15) watchdog_update();
    }
    const uint8_t *flash = sector_ptr((uint32_t)at) + HDR;
    if (crc32(flash, size) != h.crc) {
        printf("fcache: verify failed for %s\n", key);
        return NULL;
    }
    entry_t *e = &index_[nentries++];
    e->first = (uint16_t)at;
    e->nsect = (uint16_t)n;
    e->hash = h.hash;
    e->seq = h.seq;
    e->live = 1;
    advance_head((uint32_t)at, n);
    if (dx_fcache_verbose) printf("fcache: + %s (%lu KB, %lu ms)\n", key, (unsigned long)(size / 1024),
           (unsigned long)((time_us_32() - t0) / 1000));
    return flash;
}

/* ---- entries written in pieces ---- */

/* the first sector waits in PSRAM (the header goes in last) */
static uint8_t first_sector[SECTOR] __attribute__((section(".psram_bss")));

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, uint32_t n) {
    if (!crc_table[1]) (void)crc32(p, 0);
    crc = ~crc;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

/* the XIP cache's dirty lines over a copy into the PSRAM written back
 * (dx_fcache_dvl.hpp DxCleanCopy: the prefetch streams past the cache) */
void dx_clean_copy(const void *p, size_t size) {
    const uintptr_t a = (uintptr_t)p;
    if (a >= 0x11000000u && a < 0x12000000u) xip_cache_clean_range(a - XIP_BASE, size);
}

/* A level's sets are about to load (monster.cpp, biggest first): the level
 * rings written from their start again, so that they pack there instead of
 * from wherever the last level stopped (which split the room level 16's
 * 3.4 MB set needs) */
void dx_fcache_level_start(void) {
    zones[1].head = zones[1].start;
    zones[2].head = zones[2].start;
}

bool dx_fcache_begin(const char *key, uint32_t max_size) {
    if (!ready || w.open || nentries >= MAX_ENTRIES) {
        printf("fcache: %s not streamed (%s)\n", key, !ready ? "not ready" : w.open ? "another is open" : "the index is full");
        return false;
    }
    extern size_t dx_heap_psram_free(void);
    if (dx_fcache_verbose)
        printf("fcache: streaming %s (up to %lu KB, %u KB heap free)\n", key, (unsigned long)(max_size / 1024),
               (unsigned)(dx_heap_psram_free() / 1024));
    uint32_t n = (max_size + HDR + SECTOR - 1) / SECTOR;
    int at = place(n, zone_for(key, n));
    if (at < 0) {
        int z = zone_for(key, n);
        printf("fcache: no room for %s (%lu KB) in ring %d; in use there:\n", key, (unsigned long)(max_size / 1024), z);
        for (int i = 0; i < nentries; i++)
            if (index_[i].live && zone_of_sector(index_[i].first) == z)
                printf("  %4u+%3u x%u %s\n", index_[i].first, index_[i].nsect, index_[i].live,
                       ((const hdr_t *)sector_ptr(index_[i].first))->key);
        return false;
    }
    erase_sectors((uint32_t)at, n);
    for (int i = 0; i < nentries;) {
        entry_t *e = &index_[i];
        if (!e->live && ((const hdr_t *)sector_ptr(e->first))->magic != MAGIC)
            drop(i);
        else
            i++;
    }
    w.open = true;
    w.at = (uint32_t)at;
    w.nmax = n;
    w.written = 0;
    w.crc = 0;
    memset(w.key, 0, sizeof(w.key));
    strncpy(w.key, key, KEYLEN - 1);
    memset(first_sector, 0xff, SECTOR);
    /* claimed: the next placement starts after it */
    advance_head((uint32_t)at, n);
    return true;
}

bool dx_fcache_write(const void *data, uint32_t size) {
    if (!w.open) return false;
    if (w.written + size + HDR > w.nmax * SECTOR) {
        printf("fcache: %s is bigger than reserved (%lu + %lu > %lu KB)\n", w.key, (unsigned long)w.written,
               (unsigned long)size, (unsigned long)(w.nmax * SECTOR / 1024));
        dx_fcache_abort();
        return false;
    }
    const uint8_t *src = (const uint8_t *)data;
    w.crc = crc32_update(w.crc, src, size);
    while (size) {
        uint32_t pos = HDR + w.written; /* from the entry start */
        uint32_t s = pos / SECTOR, off = pos % SECTOR;
        uint32_t c = SECTOR - off < size ? SECTOR - off : size;
        if (s == 0) {
            memcpy(first_sector + off, src, c);
        } else {
            if (off == 0) memset(stage, 0xff, SECTOR);
            memcpy(stage + off, src, c);
            if (off + c == SECTOR) program_sector(w.at + s);
        }
        src += c;
        size -= c;
        w.written += c;
        if ((w.written & 0xFFFF) < c) watchdog_update();
    }
    return true;
}

void dx_fcache_patch(uint32_t offset, const void *data, uint32_t size) {
    if (w.open && HDR + offset + size <= SECTOR) memcpy(first_sector + HDR + offset, data, size);
}

void dx_fcache_abort(void) {
    if (w.open) printf("fcache: %s aborted\n", w.key);
    w.open = false;
}

const void *dx_fcache_finish(uint32_t *size) {
    if (!w.open) {
        printf("fcache: finish without an open entry\n");
        return NULL;
    }
    w.open = false;
    uint32_t end = HDR + w.written;
    uint32_t used = (end + SECTOR - 1) / SECTOR;
    if (used > 1 && end % SECTOR) program_sector(w.at + used - 1); /* the partial last sector */
    /* the crc of the data as stored: the first sector's part (patched) from
     * PSRAM, the rest from the flash */
    uint32_t n0 = w.written < SECTOR - HDR ? w.written : SECTOR - HDR;
    uint32_t crc = crc32_update(0, first_sector + HDR, n0);
    crc = crc32_update(crc, sector_ptr(w.at + 1), w.written - n0);
    hdr_t h;
    memset(&h, 0, sizeof(h));
    h.magic = MAGIC;
    h.seq = next_seq++;
    h.hash = key_hash(w.key);
    h.size = w.written;
    h.crc = crc;
    h.sectors = used;
    memcpy(h.key, w.key, KEYLEN);
    memcpy(first_sector, &h, HDR);
    memcpy(stage, first_sector, SECTOR);
    program_sector(w.at);
    const uint8_t *flash = sector_ptr(w.at) + HDR;
    if (crc32(flash, w.written) != crc) {
        printf("fcache: verify failed for %s\n", w.key);
        return NULL;
    }
    entry_t *e = &index_[nentries++];
    e->first = (uint16_t)w.at;
    e->nsect = (uint16_t)used;
    e->hash = h.hash;
    e->seq = h.seq;
    e->live = 1;
    /* the unused reserved sectors are still erased */
    for (uint32_t k = used; k < w.nmax; k++) set_erased(w.at + k, true);
    advance_head(w.at, used);
    if (size) *size = w.written;
    if (dx_fcache_verbose) printf("fcache: + %s (%lu KB, streamed)\n", w.key, (unsigned long)(w.written / 1024));
    return flash;
}
