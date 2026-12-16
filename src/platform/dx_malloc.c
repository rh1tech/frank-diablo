/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The C heap (from frank-quake2's q2_malloc.c): newlib's allocator entry
 * points (_malloc_r & co) are replaced by two dlmalloc mspaces, one on the
 * SRAM left after .bss, one on the PSRAM left after .psram_bss. Once PSRAM
 * is up every allocation goes there (operator new too: libstdc++ calls
 * malloc); the SRAM heap serves what was allocated before, and explicit
 * dx_sram_malloc() requests. free/realloc dispatch on the address.
 *
 * dlmalloc is built without locks: only core 0 allocates. It is frank-sdk's
 * (platform/dlmalloc_frank.c); this heap replaces frank-sdk's own
 * (FRANK_OWN_HEAP), which calls it through the frank_* functions at the end.
 */

#include <errno.h>
#include <reent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dx_platform.h"
#include "hardware/structs/watchdog.h"
#include "pico/platform.h"

typedef void *mspace;
extern mspace create_mspace_with_base(void *base, size_t capacity, int locked);
extern void *mspace_malloc(mspace msp, size_t bytes);
extern void *mspace_memalign(mspace msp, size_t alignment, size_t bytes);
extern void *mspace_realloc(mspace msp, void *ptr, size_t bytes);
extern void mspace_free(mspace msp, void *ptr);
extern size_t mspace_usable_size(const void *ptr);

extern uint8_t end[];          /* end of .bss: start of the SRAM heap */
extern uint8_t __HeapLimit[];  /* end of the RAM region */
extern uint8_t __psram_heap_start__[];

#define PSRAM_BASE 0x11000000u
#define PSRAM_END  0x11800000u

static mspace sram_msp, psram_msp, persist_msp;
/* the top of the PSRAM: an arena for the game's long-lived sprites copied
 * from the flash cache (the hero's animations, dx_fcache_dvl.hpp), apart
 * from the levels' heap so that they cannot split it */
#ifndef DX_PERSIST_KB
#define DX_PERSIST_KB 1024
#endif
static uintptr_t persist_base;
static size_t persist_used;
static size_t sram_size, sram_used;
static size_t psram_size, psram_used, psram_peak;

static inline bool is_psram(const void *p) {
    uintptr_t a = (uintptr_t)p;
    return a >= PSRAM_BASE && a < PSRAM_END;
}

static void sram_init(void) {
    uintptr_t b = ((uintptr_t)end + 15) & ~(uintptr_t)15;
    sram_size = (uintptr_t)__HeapLimit > b ? (uintptr_t)__HeapLimit - b : 0;
    if (sram_size >= 1024) sram_msp = create_mspace_with_base((void *)b, sram_size, 0);
}

/* After the PSRAM is up (frank-sdk's constructor): until then everything comes from SRAM (stdio, the
 * SDK's early allocations). */
void dx_heap_init(void) {
    if (!sram_msp) sram_init();
    uintptr_t pb = ((uintptr_t)__psram_heap_start__ + 4095) & ~(uintptr_t)4095;
    persist_base = PSRAM_END - (size_t)DX_PERSIST_KB * 1024u;
    psram_size = persist_base - pb;
    psram_msp = create_mspace_with_base((void *)pb, psram_size, 0);
    persist_msp = create_mspace_with_base((void *)persist_base, PSRAM_END - persist_base, 0);
}

void dx_heap_report(void) {
    printf("heap: SRAM %u/%u KB, PSRAM %u/%u KB (peak %u KB), sprite arena %u/%u KB\n", (unsigned)(sram_used / 1024),
           (unsigned)(sram_size / 1024), (unsigned)(psram_used / 1024), (unsigned)(psram_size / 1024),
           (unsigned)(psram_peak / 1024), (unsigned)(persist_used / 1024), (unsigned)DX_PERSIST_KB);
}

size_t dx_heap_psram_free(void) { return psram_size - psram_used; }

static inline bool is_persist(const void *p) { return persist_base && (uintptr_t)p >= persist_base && (uintptr_t)p < PSRAM_END; }

/* the arena (NULL when full) */
void *dx_persist_malloc(size_t n) {
    if (!persist_msp) return NULL;
    void *p = mspace_malloc(persist_msp, n);
    if (p) persist_used += mspace_usable_size(p);
    return p;
}

/* ---- "heap mark" / "heap diff" (console builds): the PSRAM blocks of
 * DX_TRACE_MIN bytes and more still allocated, each with the return
 * addresses found on the stack when it was taken (tools: addr2line), so that
 * what a step left behind shows (a game loaded again and again leaked) ---- */
#if DX_CONSOLE_USB
#define DX_TRACE_MIN 16384
#define DX_TRACE_N 512
#define DX_TRACE_RA 6
typedef struct {
    void *p;
    uint32_t size, gen;
    uint32_t ra[DX_TRACE_RA];
} trace_t;
static trace_t traces[DX_TRACE_N] __attribute__((section(".psram_bss")));
static uint32_t trace_gen = 1, trace_mark, trace_lost;
extern uint8_t __etext[];

static void __attribute__((noinline)) trace_add(void *p, size_t n) {
    if (n < DX_TRACE_MIN) return;
    for (int i = 0; i < DX_TRACE_N; i++)
        if (!traces[i].p) {
            trace_t *t = &traces[i];
            t->p = p;
            t->size = (uint32_t)n;
            t->gen = trace_gen;
            /* the words on the stack that look like Thumb return addresses
             * into the code in flash */
            const uint32_t *sp = (const uint32_t *)__builtin_frame_address(0);
            int k = 0;
            for (int w = 0; w < 160 && k < DX_TRACE_RA; w++) {
                uint32_t v = sp[w];
                if ((v & 1) && v >= 0x10000000u && v < (uint32_t)__etext) t->ra[k++] = v;
            }
            while (k < DX_TRACE_RA) t->ra[k++] = 0;
            return;
        }
    trace_lost++;
}

static void trace_del(void *p) {
    if (mspace_usable_size(p) < DX_TRACE_MIN) return; /* never traced: no search (every free came here) */
    for (int i = 0; i < DX_TRACE_N; i++)
        if (traces[i].p == p) {
            traces[i].p = NULL;
            return;
        }
}

static uint32_t trace_peak_kb; /* "heap peak KB": the table dumped once when the PSRAM used passes it */
void dx_heap_trace_cmd(const char *arg);
static void trace_peak_check(void) {
    if (trace_peak_kb && psram_used / 1024 >= trace_peak_kb) {
        trace_peak_kb = 0;
        printf("HEAP passed the mark: PSRAM %u KB used\n", (unsigned)(psram_used / 1024));
        dx_heap_trace_cmd("all");
    }
}

void dx_heap_trace_cmd(const char *arg) {
    if (!strncmp(arg, "peak", 4)) {
        trace_peak_kb = (uint32_t)atoi(arg + 4);
        printf("HEAP dump at %lu KB used\n", (unsigned long)trace_peak_kb);
        return;
    }
    if (!strncmp(arg, "mark", 4)) {
        trace_mark = trace_gen++;
        printf("HEAP mark %lu: PSRAM %u KB used\n", (unsigned long)trace_mark, (unsigned)(psram_used / 1024));
        return;
    }
    size_t total = 0;
    int n = 0;
    for (int i = 0; i < DX_TRACE_N; i++) {
        const trace_t *t = &traces[i];
        if (!t->p || (!strncmp(arg, "diff", 4) && t->gen <= trace_mark)) continue;
        total += t->size;
        n++;
        printf("HEAP %p %6lu gen %lu ra", t->p, (unsigned long)t->size, (unsigned long)t->gen);
        for (int k = 0; k < DX_TRACE_RA && t->ra[k]; k++) printf(" %08lx", (unsigned long)t->ra[k]);
        printf("\n");
    }
    printf("HEAP %d blocks, %u KB (of %u KB used; %lu not traced)\n", n, (unsigned)(total / 1024),
           (unsigned)(psram_used / 1024), (unsigned long)trace_lost);
}
#else
static inline void trace_add(void *p, size_t n) { (void)p, (void)n; }
static inline void trace_del(void *p) { (void)p; }
void dx_heap_trace_cmd(const char *arg) { (void)arg; } /* (no console) */
#endif

static void *sram_alloc(size_t n, size_t align) {
    if (!sram_msp) sram_init();
    if (!sram_msp) return NULL;
    void *p = align > 8 ? mspace_memalign(sram_msp, align, n) : mspace_malloc(sram_msp, n);
    if (p) sram_used += mspace_usable_size(p);
    return p;
}

static void *psram_alloc(size_t n, size_t align) {
    if (!psram_msp) return NULL;
    void *p = align > 8 ? mspace_memalign(psram_msp, align, n) : mspace_malloc(psram_msp, n);
    if (p) {
        psram_used += mspace_usable_size(p);
        if (psram_used > psram_peak) psram_peak = psram_used;
        trace_add(p, n);
#if DX_CONSOLE_USB
        trace_peak_check();
#endif
    }
    return p;
}

static void *any_alloc(size_t n, size_t align) {
    void *p = psram_msp ? psram_alloc(n, align) : NULL;
    if (!p) p = sram_alloc(n, align);
    return p;
}

void *dx_sram_malloc(size_t n) { return sram_alloc(n, 8); }

/* the flash asset cache (src/port/dx_fcache.c): sprites used in place in
 * flash are "freed" by releasing their entry */
__attribute__((weak)) void dx_fcache_release(const void *p) { (void)p; }

void dx_free(void *p) {
    if (!p) return;
    if ((uintptr_t)p >= 0x10000000u && (uintptr_t)p < 0x11000000u) {
        dx_fcache_release(p);
        return;
    }
    if (is_persist(p)) {
        persist_used -= mspace_usable_size(p);
        mspace_free(persist_msp, p);
    } else if (is_psram(p)) {
        trace_del(p);
        psram_used -= mspace_usable_size(p);
        mspace_free(psram_msp, p);
    } else if (sram_msp) {
        sram_used -= mspace_usable_size(p);
        mspace_free(sram_msp, p);
    }
}

static void *dx_realloc(void *p, size_t n) {
    if (!p) return any_alloc(n, 8);
    if (!n) {
        dx_free(p);
        return NULL;
    }
    size_t old = mspace_usable_size(p);
    if (n <= old) return p;
    /* grow in place within the same heap first */
    if (is_persist(p)) { /* not grown there: moved to the heap */
        void *q = any_alloc(n, 8);
        if (!q) return NULL;
        memcpy(q, p, old);
        dx_free(p);
        return q;
    }
    mspace m = is_psram(p) ? psram_msp : sram_msp;
    if (m == psram_msp) trace_del(p);
    void *q = mspace_realloc(m, p, n);
    if (q) {
        if (m == psram_msp) trace_add(q, n);
        size_t now = mspace_usable_size(q);
        if (m == psram_msp) {
            psram_used += now - old;
            if (psram_used > psram_peak) psram_peak = psram_used;
        } else {
            sram_used += now - old;
        }
        return q;
    }
    if (m == psram_msp) trace_add(p, old); /* not moved: still there */
    q = any_alloc(n, 8);
    if (!q) return NULL;
    memcpy(q, p, old);
    dx_free(p);
    return q;
}

/* ---- newlib's allocator entry points ---- */

/* the heap has no locks: only core 0 may allocate (core 1 draws part of the
 * view: anything it allocates is a bug, reported once) */
static void check_core(size_t n) {
    static bool told;
    if (get_core_num() != 0 && !told) {
        told = true;
        printf("*** malloc(%u) on core 1\n", (unsigned)n);
    }
}

#define OOM_TAG 0xAA000000u
/* at boot: the last one ran out of memory (then most likely crashed) */
void dx_heap_oom_report(void) {
    if ((watchdog_hw->scratch[2] & 0xFF000000u) != OOM_TAG) return;
    printf("boot: the last boot ran out of memory: %lu bytes asked, PSRAM %lu KB used (peak %lu KB)\n",
           (unsigned long)(watchdog_hw->scratch[2] & 0xFFFFFFu), (unsigned long)(watchdog_hw->scratch[1] & 0xFFFFu),
           (unsigned long)(watchdog_hw->scratch[1] >> 16));
    watchdog_hw->scratch[1] = watchdog_hw->scratch[2] = 0;
}

void *_malloc_r(struct _reent *r, size_t n) {
    check_core(n);
    void *p = any_alloc(n, 8);
    if (!p) {
        r->_errno = ENOMEM;
        /* kept across the reboot a crash may follow (dx_heap_oom_report);
         * scratch 3 is dx_settings.c's */
        const uint32_t used_kb = psram_used / 1024 > 0xFFFF ? 0xFFFF : psram_used / 1024;
        const uint32_t peak_kb = psram_peak / 1024 > 0xFFFF ? 0xFFFF : psram_peak / 1024;
        watchdog_hw->scratch[1] = used_kb | peak_kb << 16;
        watchdog_hw->scratch[2] = OOM_TAG | (uint32_t)(n > 0xFFFFFF ? 0xFFFFFF : n);
        printf("*** out of memory: %u bytes (PSRAM %u KB used of %u KB, peak %u KB)\n", (unsigned)n,
               (unsigned)(psram_used / 1024), (unsigned)(psram_size / 1024), (unsigned)(psram_peak / 1024));
#if DX_CONSOLE_USB
        static bool dumped; /* what holds the heap, once */
        if (!dumped) {
            dumped = true;
            dx_heap_trace_cmd("all");
        }
#endif
    }
    return p;
}

void _free_r(struct _reent *r, void *p) {
    (void)r;
    dx_free(p);
}

void *_realloc_r(struct _reent *r, void *p, size_t n) {
    void *q = dx_realloc(p, n);
    if (!q && n) r->_errno = ENOMEM;
    return q;
}

void *_calloc_r(struct _reent *r, size_t a, size_t b) {
    size_t n = a * b;
    if (b && n / b != a) {
        r->_errno = ENOMEM;
        return NULL;
    }
    void *p = _malloc_r(r, n);
    if (p) memset(p, 0, n);
    return p;
}

void *_memalign_r(struct _reent *r, size_t align, size_t n) {
    void *p = any_alloc(n, align);
    if (!p) r->_errno = ENOMEM;
    return p;
}

size_t _malloc_usable_size_r(struct _reent *r, void *p) {
    (void)r;
    return mspace_usable_size(p);
}

/* ---- frank-sdk's calls into the heap (FRANK_OWN_HEAP) ---- */

/* its constructor, once the PSRAM is up */
void frank_heap_init(size_t psram_bytes) {
    (void)psram_bytes;
    if (!psram_msp) dx_heap_init();
}

void frank_heap_report(void) { dx_heap_report(); }

void *frank_sram_malloc(size_t n) { return sram_alloc(n, 8); }

void *frank_psram_malloc(size_t n) { return psram_alloc(n, 8); }
