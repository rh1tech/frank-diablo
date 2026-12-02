/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * newlib file syscalls (from frank-quake2's q2_fs.c) on FatFs, read and
 * write: the engine keeps its stdio and SDL_RWFromFile (the MPQs,
 * diablo.ini, the saves). Paths are FatFs paths ("/diablo/DIABDAT.MPQ").
 * Under /rom/ are the files built into the firmware (dx_romfs.c: the
 * engine's own assets), read in place from flash.
 *
 * Read-only files get a FatFs fast-seek cluster map: the MPQ is read at
 * random offsets, and without one each seek back walks the FAT chain.
 * Reads go straight into the caller's buffer, PSRAM included: the SD card
 * driver reads with the CPU (spi_read_blocking, at most a FIFO's worth in
 * flight), no DMA, so a slow PSRAM store cannot lose data.
 *
 * Core 0 only: FatFs is built without locks.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "ff.h" /* its directory type is FFDIR: no clash with <dirent.h> */
#include <dirent.h>
#include "pico/stdio.h"
#include "pico/time.h"
#include "dx_romfs.h"

#define FIRST_FD   3
#define MAX_FILES  12 /* the MPQ (a few handles), saves, diablo.ini, ROM files */
#define CLMT_WORDS 32 /* a contiguous file needs 4; fragmented ones get a heap map */

typedef struct {
    FIL fil;
    DWORD clmt[CLMT_WORDS];
    DWORD *big_clmt;
    bool used;
    /* a /rom/ file: its bytes in flash */
    const uint8_t *rom;
    uint32_t rom_size, rom_pos;
} qfile_t;

/* in PSRAM: SRAM is short, and with FF_FS_TINY these are bookkeeping only
 * (the sectors go through the volume's window, in SRAM) */
static qfile_t files[MAX_FILES] __attribute__((section(".psram_bss")));

static qfile_t *file_of(int fd) {
    int i = fd - FIRST_FD;
    return (i >= 0 && i < MAX_FILES && files[i].used) ? &files[i] : NULL;
}

static int fr_errno(FRESULT fr) {
    switch (fr) {
    case FR_OK: return 0;
    case FR_NO_FILE:
    case FR_NO_PATH:
    case FR_INVALID_NAME: return ENOENT;
    case FR_DENIED:
    case FR_WRITE_PROTECTED: return EACCES;
    case FR_EXIST: return EEXIST;
    case FR_TOO_MANY_OPEN_FILES: return EMFILE;
    case FR_NOT_ENOUGH_CORE: return ENOMEM;
    default: return EIO;
    }
}

/* Fast seek for a file opened read-only; harmless if it fails. */
static void map_clusters(qfile_t *f) {
    f->clmt[0] = CLMT_WORDS;
    f->fil.cltbl = f->clmt;
    FRESULT fr = f_lseek(&f->fil, CREATE_LINKMAP);
    if (fr == FR_NOT_ENOUGH_CORE) {
        DWORD need = f->clmt[0];
        f->big_clmt = malloc(need * sizeof(DWORD));
        if (f->big_clmt) {
            f->big_clmt[0] = need;
            f->fil.cltbl = f->big_clmt;
            fr = f_lseek(&f->fil, CREATE_LINKMAP);
        }
    }
    if (fr != FR_OK) {
        f->fil.cltbl = NULL;
        free(f->big_clmt);
        f->big_clmt = NULL;
    }
}

int _open(const char *fn, int oflag, ...) {
    int i;
    for (i = 0; i < MAX_FILES && files[i].used; i++)
        ;
    if (i == MAX_FILES) {
        errno = EMFILE;
        return -1;
    }
    qfile_t *f = &files[i];
    if (dx_romfs_is_rom(fn)) {
        const uint8_t *data;
        uint32_t size;
        if ((oflag & O_ACCMODE) != O_RDONLY || !dx_romfs_find(fn, &data, &size)) {
            errno = (oflag & O_ACCMODE) != O_RDONLY ? EROFS : ENOENT;
            return -1;
        }
        memset(f, 0, sizeof(*f));
        f->used = true;
        f->rom = data;
        f->rom_size = size;
        return FIRST_FD + i;
    }
    BYTE mode;
    switch (oflag & O_ACCMODE) {
    case O_RDONLY: mode = FA_READ; break;
    case O_WRONLY: mode = FA_WRITE; break;
    default: mode = FA_READ | FA_WRITE; break;
    }
    if (oflag & O_CREAT) {
        if (oflag & O_EXCL) mode |= FA_CREATE_NEW;
        else if (oflag & O_TRUNC) mode |= FA_CREATE_ALWAYS;
        else mode |= FA_OPEN_ALWAYS;
    } else if (oflag & O_TRUNC) {
        mode |= FA_CREATE_ALWAYS;
    }
    if (oflag & O_APPEND) mode |= FA_OPEN_APPEND;

    memset(f, 0, sizeof(*f));
    FRESULT fr = f_open(&f->fil, fn, mode);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    f->used = true;
    if (mode == FA_READ && f_size(&f->fil) > 64 * 1024) map_clusters(f);
    return FIRST_FD + i;
}

int _close(int fd) {
    qfile_t *f = file_of(fd);
    if (!f) {
        errno = EBADF;
        return -1;
    }
    if (f->rom) {
        f->rom = NULL;
        f->used = false;
        return 0;
    }
    FRESULT fr = f_close(&f->fil);
    free(f->big_clmt);
    f->big_clmt = NULL;
    f->used = false;
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return 0;
}

extern void platform_watchdog_feed(void);

int _read(int fd, char *buf, int len) {
    platform_watchdog_feed(); /* level loads read for many seconds */
    if (fd == 0) return stdio_get_until(buf, len, at_the_end_of_time);
    qfile_t *f = file_of(fd);
    if (!f) {
        errno = EBADF;
        return -1;
    }
    if (f->rom) {
        uint32_t n = f->rom_size - f->rom_pos;
        if ((uint32_t)len < n) n = (uint32_t)len;
        memcpy(buf, f->rom + f->rom_pos, n);
        f->rom_pos += n;
        return (int)n;
    }
    UINT got = 0;
    FRESULT fr = f_read(&f->fil, buf, (UINT)len, &got);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return (int)got;
}

int _write(int fd, char *buf, int len) {
    if (fd == 1 || fd == 2) {
        stdio_put_string(buf, len, false, true);
        return len;
    }
    qfile_t *f = file_of(fd);
    if (!f) {
        errno = EBADF;
        return -1;
    }
    if (f->rom) {
        errno = EROFS;
        return -1;
    }
    UINT put = 0;
    FRESULT fr = f_write(&f->fil, buf, (UINT)len, &put);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return (int)put;
}

off_t _lseek(int fd, off_t off, int whence) {
    qfile_t *f = file_of(fd);
    if (!f) {
        errno = EBADF;
        return -1;
    }
    if (f->rom) {
        int64_t b = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)f->rom_pos : (int64_t)f->rom_size;
        int64_t q = b + off;
        if (q < 0) {
            errno = EINVAL;
            return -1;
        }
        f->rom_pos = q > f->rom_size ? f->rom_size : (uint32_t)q;
        return (off_t)q;
    }
    int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)f_tell(&f->fil) : (int64_t)f_size(&f->fil);
    int64_t p = base + off;
    if (p < 0) {
        errno = EINVAL;
        return -1;
    }
    /* a fast-seek map cannot extend the file: seeking past the end of a
     * read-only file only has to fail the next read, as it does */
    if (f->fil.cltbl && p > (int64_t)f_size(&f->fil)) p = (int64_t)f_size(&f->fil);
    FRESULT fr = f_lseek(&f->fil, (FSIZE_t)p);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return (off_t)p;
}

int _fstat(int fd, struct stat *st) {
    memset(st, 0, sizeof(*st));
    if (fd < FIRST_FD) {
        st->st_mode = S_IFCHR;
        return 0;
    }
    qfile_t *f = file_of(fd);
    if (!f) {
        errno = EBADF;
        return -1;
    }
    st->st_mode = S_IFREG;
    st->st_size = f->rom ? (off_t)f->rom_size : (off_t)f_size(&f->fil);
    st->st_blksize = 512;
    return 0;
}

int _isatty(int fd) {
    return fd >= 0 && fd < FIRST_FD;
}

int _stat(const char *path, struct stat *st) {
    FILINFO fi;
    memset(st, 0, sizeof(*st));
    if (dx_romfs_is_rom(path)) {
        const uint8_t *data;
        uint32_t size;
        if (!dx_romfs_find(path, &data, &size)) {
            if (dx_romfs_is_dir(path)) {
                st->st_mode = S_IFDIR;
                return 0;
            }
            errno = ENOENT;
            return -1;
        }
        st->st_mode = S_IFREG;
        st->st_size = (off_t)size;
        return 0;
    }
    FRESULT fr = f_stat(path, &fi);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    st->st_mode = (fi.fattrib & AM_DIR) ? S_IFDIR : S_IFREG;
    st->st_size = (off_t)fi.fsize;
    return 0;
}

int stat(const char *path, struct stat *st) {
    return _stat(path, st);
}

int access(const char *path, int mode) {
    struct stat st;
    if (_stat(path, &st) != 0) return -1;
    if ((mode & W_OK) && dx_romfs_is_rom(path)) {
        errno = EROFS;
        return -1;
    }
    return 0;
}

int truncate(const char *path, off_t length) {
    static FIL f;
    FRESULT fr = f_open(&f, path, FA_WRITE);
    if (fr == FR_OK) fr = f_lseek(&f, (FSIZE_t)length);
    if (fr == FR_OK) fr = f_truncate(&f);
    f_close(&f);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return 0;
}

int ftruncate(int fd, off_t length) {
    qfile_t *f = file_of(fd);
    if (!f || f->rom) {
        errno = EBADF;
        return -1;
    }
    FSIZE_t pos = f_tell(&f->fil);
    FRESULT fr = f_lseek(&f->fil, (FSIZE_t)length);
    if (fr == FR_OK) fr = f_truncate(&f->fil);
    f_lseek(&f->fil, pos < (FSIZE_t)length ? pos : (FSIZE_t)length);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return 0;
}

int _unlink(const char *path) {
    FRESULT fr = f_unlink(path);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return 0;
}

int _rename(const char *from, const char *to) {
    f_unlink(to); /* POSIX rename replaces the target, FatFs does not */
    FRESULT fr = f_rename(from, to);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return 0;
}

int rename(const char *from, const char *to) {
    return _rename(from, to);
}

int remove(const char *path) {
    return _unlink(path);
}

int unlink(const char *path) {
    return _unlink(path);
}

int mkdir(const char *path, mode_t mode) {
    (void)mode;
    FRESULT fr = f_mkdir(path);
    if (fr != FR_OK) {
        errno = fr_errno(fr);
        return -1;
    }
    return 0;
}

/* ---- directories (Sys_FindFirst: save slots, SV_WipeSavegame) ---- */

struct dx_dir {
    FFDIR dir;
    struct dirent ent;
};

DIR *opendir(const char *path) {
    struct dx_dir *d = malloc(sizeof(*d));
    if (!d) {
        errno = ENOMEM;
        return NULL;
    }
    FRESULT fr = f_opendir(&d->dir, path);
    if (fr != FR_OK) {
        free(d);
        errno = fr_errno(fr);
        return NULL;
    }
    return d;
}

struct dirent *readdir(DIR *d) {
    FILINFO fi;
    if (f_readdir(&d->dir, &fi) != FR_OK || !fi.fname[0]) return NULL;
    d->ent.d_type = (fi.fattrib & AM_DIR) ? DT_DIR : DT_REG;
    strncpy(d->ent.d_name, fi.fname, sizeof(d->ent.d_name) - 1);
    d->ent.d_name[sizeof(d->ent.d_name) - 1] = 0;
    return &d->ent;
}

int closedir(DIR *d) {
    f_closedir(&d->dir);
    free(d);
    return 0;
}

/* ---- "sdtest": raw read throughput of the SD card (FatFs, into SRAM) ---- */

void dx_sd_bench(const char *path) {
    static FIL f;
    static const UINT sizes[] = {512, 4096, 16384};
    uint8_t *staging = malloc(16384);
    if (!staging) return;
    if (f_open(&f, path, FA_READ) != FR_OK) {
        printf("sdtest: no %s\n", path);
        free(staging);
        return;
    }
    for (unsigned k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        f_lseek(&f, (FSIZE_t)k * 8 * 1024 * 1024);
        uint32_t total = 0, t0 = time_us_32();
        while (total < 1024 * 1024) {
            UINT got = 0;
            if (f_read(&f, staging, sizes[k], &got) != FR_OK || !got) break;
            total += got;
        }
        uint32_t us = time_us_32() - t0;
        printf("sdtest: %u-byte reads: %lu KB in %lu ms, %lu KB/s\n", sizes[k], (unsigned long)(total / 1024),
               (unsigned long)(us / 1000), (unsigned long)((uint64_t)total * 1000000 / 1024 / (us + 1)));
    }
    f_close(&f);
    free(staging);
}
