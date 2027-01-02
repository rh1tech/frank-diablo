/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The SDL 1.2 subset (include/SDL.h) on src/sdl/plat.h. Single-threaded:
 * the event queue, the surfaces and the "threads" all belong to the game
 * thread (core 0 on the board).
 */

#include "SDL.h"
#include "plat.h"

#include <errno.h>

/* ---- version, errors, init ------------------------------------------ */

const SDL_version *SDL_Linked_Version(void) {
    static const SDL_version v = {SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL};
    return &v;
}

static char error_text[256];

int SDL_SetError(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(error_text, sizeof(error_text), fmt, ap);
    va_end(ap);
    return -1;
}

const char *SDL_GetError(void) { return error_text; }
void SDL_ClearError(void) { error_text[0] = 0; }

static Uint32 inited;
int SDL_Init(Uint32 flags) {
    inited |= flags;
    return 0;
}
int SDL_InitSubSystem(Uint32 flags) { return SDL_Init(flags); }
void SDL_QuitSubSystem(Uint32 flags) { inited &= ~flags; }
Uint32 SDL_WasInit(Uint32 flags) { return inited & (flags ? flags : SDL_INIT_EVERYTHING); }
void SDL_Quit(void) { inited = 0; }

size_t SDL_strlcpy(char *dst, const char *src, size_t maxlen) {
    size_t n = strlen(src);
    if (maxlen) {
        size_t c = n < maxlen - 1 ? n : maxlen - 1;
        memcpy(dst, src, c);
        dst[c] = 0;
    }
    return n;
}

/* The engine converts between UTF-8 and itself only: hand the bytes back. */
char *SDL_iconv_string(const char *tocode, const char *fromcode, const char *inbuf, size_t inbytesleft) {
    (void)tocode;
    (void)fromcode;
    char *s = (char *)malloc(inbytesleft + 4);
    if (!s) return NULL;
    memcpy(s, inbuf, inbytesleft);
    memset(s + inbytesleft, 0, 4);
    return s;
}

/* ---- timer ---------------------------------------------------------- */

Uint32 SDL_GetTicks(void) { return plat_ticks_ms(); }
void SDL_Delay(Uint32 ms) { plat_delay_ms(ms); }

/* ---- rwops ---------------------------------------------------------- */

SDL_RWops *SDL_AllocRW(void) {
    SDL_RWops *rw = (SDL_RWops *)calloc(1, sizeof(SDL_RWops));
    if (!rw) SDL_OutOfMemory();
    return rw;
}

void SDL_FreeRW(SDL_RWops *area) { free(area); }

static int stdio_seek(SDL_RWops *ctx, int offset, int whence) {
    static const int w[3] = {SEEK_SET, SEEK_CUR, SEEK_END};
    if (whence < 0 || whence > 2) return SDL_SetError("bad whence");
    if (fseek(ctx->hidden.stdio.fp, offset, w[whence]) != 0) return SDL_SetError("seek error");
    return (int)ftell(ctx->hidden.stdio.fp);
}

static int stdio_read(SDL_RWops *ctx, void *ptr, int size, int maxnum) {
    size_t n = fread(ptr, (size_t)size, (size_t)maxnum, ctx->hidden.stdio.fp);
    if (n == 0 && ferror(ctx->hidden.stdio.fp)) return SDL_SetError("read error");
    return (int)n;
}

static int stdio_write(SDL_RWops *ctx, const void *ptr, int size, int num) {
    size_t n = fwrite(ptr, (size_t)size, (size_t)num, ctx->hidden.stdio.fp);
    if (n == 0 && ferror(ctx->hidden.stdio.fp)) return SDL_SetError("write error");
    return (int)n;
}

static int stdio_close(SDL_RWops *ctx) {
    if (ctx->hidden.stdio.autoclose) fclose(ctx->hidden.stdio.fp);
    SDL_FreeRW(ctx);
    return 0;
}

SDL_RWops *SDL_RWFromFP(FILE *fp, int autoclose) {
    SDL_RWops *rw = SDL_AllocRW();
    if (!rw) return NULL;
    rw->seek = stdio_seek;
    rw->read = stdio_read;
    rw->write = stdio_write;
    rw->close = stdio_close;
    rw->hidden.stdio.fp = fp;
    rw->hidden.stdio.autoclose = autoclose;
    return rw;
}

SDL_RWops *SDL_RWFromFile(const char *file, const char *mode) {
    FILE *fp = fopen(file, mode);
    if (!fp) {
        SDL_SetError("Couldn't open %s", file);
        return NULL;
    }
    SDL_RWops *rw = SDL_RWFromFP(fp, 1);
    if (!rw) fclose(fp);
    return rw;
}

static int mem_seek(SDL_RWops *ctx, int offset, int whence) {
    Uint8 *p;
    switch (whence) {
    case RW_SEEK_SET: p = ctx->hidden.mem.base + offset; break;
    case RW_SEEK_CUR: p = ctx->hidden.mem.here + offset; break;
    case RW_SEEK_END: p = ctx->hidden.mem.stop + offset; break;
    default: return SDL_SetError("bad whence");
    }
    if (p < ctx->hidden.mem.base) p = ctx->hidden.mem.base;
    if (p > ctx->hidden.mem.stop) p = ctx->hidden.mem.stop;
    ctx->hidden.mem.here = p;
    return (int)(p - ctx->hidden.mem.base);
}

static int mem_read(SDL_RWops *ctx, void *ptr, int size, int maxnum) {
    if (size <= 0 || maxnum <= 0) return 0;
    size_t avail = (size_t)(ctx->hidden.mem.stop - ctx->hidden.mem.here);
    size_t total = (size_t)size * (size_t)maxnum;
    if (total > avail) total = avail - avail % (size_t)size;
    memcpy(ptr, ctx->hidden.mem.here, total);
    ctx->hidden.mem.here += total;
    return (int)(total / (size_t)size);
}

/* src/aulib: memory (read anywhere) or a file (the game thread only) */
int FSDL_RWIsMem(SDL_RWops *rw) { return rw != NULL && rw->read == mem_read; }

static int mem_write(SDL_RWops *ctx, const void *ptr, int size, int num) {
    if (size <= 0 || num <= 0) return 0;
    size_t avail = (size_t)(ctx->hidden.mem.stop - ctx->hidden.mem.here);
    size_t total = (size_t)size * (size_t)num;
    if (total > avail) total = avail - avail % (size_t)size;
    memcpy(ctx->hidden.mem.here, ptr, total);
    ctx->hidden.mem.here += total;
    return (int)(total / (size_t)size);
}

static int mem_write_const(SDL_RWops *ctx, const void *ptr, int size, int num) {
    (void)ctx;
    (void)ptr;
    (void)size;
    (void)num;
    return SDL_SetError("read-only memory");
}

static int mem_close(SDL_RWops *ctx) {
    SDL_FreeRW(ctx);
    return 0;
}

SDL_RWops *SDL_RWFromMem(void *mem, int size) {
    SDL_RWops *rw = SDL_AllocRW();
    if (!rw) return NULL;
    rw->seek = mem_seek;
    rw->read = mem_read;
    rw->write = mem_write;
    rw->close = mem_close;
    rw->hidden.mem.base = rw->hidden.mem.here = (Uint8 *)mem;
    rw->hidden.mem.stop = (Uint8 *)mem + size;
    return rw;
}

SDL_RWops *SDL_RWFromConstMem(const void *mem, int size) {
    SDL_RWops *rw = SDL_RWFromMem((void *)mem, size);
    if (rw) rw->write = mem_write_const;
    return rw;
}

/* ---- pixel formats and surfaces ------------------------------------- */

static Uint8 mask_shift(Uint32 m) { return m ? (Uint8)__builtin_ctz(m) : 0; }
static Uint8 mask_loss(Uint32 m) { return (Uint8)(8 - (m ? __builtin_popcount(m) : 0)); }

static SDL_PixelFormat *alloc_format(int bpp, Uint32 R, Uint32 G, Uint32 B, Uint32 A) {
    SDL_PixelFormat *f = (SDL_PixelFormat *)calloc(1, sizeof(SDL_PixelFormat));
    if (!f) return NULL;
    f->BitsPerPixel = (Uint8)bpp;
    f->BytesPerPixel = (Uint8)((bpp + 7) / 8);
    if (bpp == 8) {
        f->palette = (SDL_Palette *)calloc(1, sizeof(SDL_Palette));
        if (f->palette) {
            f->palette->ncolors = 256;
            f->palette->colors = (SDL_Color *)calloc(256, sizeof(SDL_Color));
        }
        f->Rloss = f->Gloss = f->Bloss = f->Aloss = 8;
    } else {
        if (!R && !G && !B) { /* the SDL 1.2 defaults */
            if (bpp == 16) {
                R = 0xf800; G = 0x07e0; B = 0x001f;
            } else if (bpp >= 24) {
                R = 0xff0000; G = 0x00ff00; B = 0x0000ff;
            }
        }
        f->Rmask = R; f->Gmask = G; f->Bmask = B; f->Amask = A;
        f->Rshift = mask_shift(R); f->Gshift = mask_shift(G);
        f->Bshift = mask_shift(B); f->Ashift = mask_shift(A);
        f->Rloss = mask_loss(R); f->Gloss = mask_loss(G);
        f->Bloss = mask_loss(B); f->Aloss = mask_loss(A);
    }
    f->alpha = SDL_ALPHA_OPAQUE;
    return f;
}

static void free_format(SDL_PixelFormat *f) {
    if (!f) return;
    if (f->palette) {
        free(f->palette->colors);
        free(f->palette);
    }
    free(f);
}

SDL_Surface *SDL_CreateRGBSurfaceFrom(void *pixels, int width, int height, int depth, int pitch,
                                      Uint32 Rmask, Uint32 Gmask, Uint32 Bmask, Uint32 Amask) {
    SDL_Surface *s = (SDL_Surface *)calloc(1, sizeof(SDL_Surface));
    if (!s) {
        SDL_OutOfMemory();
        return NULL;
    }
    s->format = alloc_format(depth, Rmask, Gmask, Bmask, Amask);
    if (!s->format) {
        free(s);
        SDL_OutOfMemory();
        return NULL;
    }
    s->flags = SDL_PREALLOC;
    s->w = width;
    s->h = height;
    s->pitch = (Uint16)pitch;
    s->pixels = pixels;
    s->clip_rect.w = (Uint16)width;
    s->clip_rect.h = (Uint16)height;
    s->refcount = 1;
    return s;
}

SDL_Surface *SDL_CreateRGBSurface(Uint32 flags, int width, int height, int depth,
                                  Uint32 Rmask, Uint32 Gmask, Uint32 Bmask, Uint32 Amask) {
    int bpp = (depth + 7) / 8;
    int pitch = (width * bpp + 3) & ~3;
    void *pixels = NULL;
    if (width > 0 && height > 0) {
        pixels = calloc((size_t)height, (size_t)pitch);
        if (!pixels) {
            SDL_OutOfMemory();
            return NULL;
        }
    }
    SDL_Surface *s = SDL_CreateRGBSurfaceFrom(pixels, width, height, depth, pitch, Rmask, Gmask, Bmask, Amask);
    if (!s) {
        free(pixels);
        return NULL;
    }
    s->flags = flags & ~(Uint32)SDL_PREALLOC;
    return s;
}

static SDL_Surface *screen;

void SDL_FreeSurface(SDL_Surface *surface) {
    if (!surface || surface == screen) return;
    if (--surface->refcount > 0) return;
    if (!(surface->flags & SDL_PREALLOC)) free(surface->pixels);
    free_format(surface->format);
    free(surface);
}

int SDL_LockSurface(SDL_Surface *surface) {
    surface->locked++;
    return 0;
}

void SDL_UnlockSurface(SDL_Surface *surface) {
    if (surface->locked) surface->locked--;
}

int SDL_SetColorKey(SDL_Surface *surface, Uint32 flag, Uint32 key) {
    if (flag & SDL_SRCCOLORKEY) {
        surface->flags |= SDL_SRCCOLORKEY;
        surface->format->colorkey = key;
    } else {
        surface->flags &= ~(Uint32)SDL_SRCCOLORKEY;
        surface->format->colorkey = 0;
    }
    return 0;
}

int SDL_SetAlpha(SDL_Surface *surface, Uint32 flag, Uint8 alpha) {
    if (flag & SDL_SRCALPHA)
        surface->flags |= SDL_SRCALPHA;
    else
        surface->flags &= ~(Uint32)SDL_SRCALPHA;
    surface->format->alpha = alpha;
    return 0;
}

static int intersect(const SDL_Rect *a, const SDL_Rect *b, SDL_Rect *out) {
    int x0 = a->x > b->x ? a->x : b->x;
    int y0 = a->y > b->y ? a->y : b->y;
    int x1 = (a->x + a->w) < (b->x + b->w) ? (a->x + a->w) : (b->x + b->w);
    int y1 = (a->y + a->h) < (b->y + b->h) ? (a->y + a->h) : (b->y + b->h);
    out->x = (Sint16)x0;
    out->y = (Sint16)y0;
    out->w = (Uint16)(x1 > x0 ? x1 - x0 : 0);
    out->h = (Uint16)(y1 > y0 ? y1 - y0 : 0);
    return out->w && out->h;
}

SDL_bool SDL_SetClipRect(SDL_Surface *surface, const SDL_Rect *rect) {
    SDL_Rect full = {0, 0, (Uint16)surface->w, (Uint16)surface->h};
    if (!rect) {
        surface->clip_rect = full;
        return SDL_TRUE;
    }
    return intersect(rect, &full, &surface->clip_rect) ? SDL_TRUE : SDL_FALSE;
}

void SDL_GetClipRect(SDL_Surface *surface, SDL_Rect *rect) { *rect = surface->clip_rect; }

Uint32 SDL_MapRGBA(const SDL_PixelFormat *f, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (f->palette) {
        /* nearest palette entry */
        int best = 0;
        unsigned bestd = ~0u;
        for (int i = 0; i < f->palette->ncolors; i++) {
            const SDL_Color *c = &f->palette->colors[i];
            int dr = c->r - r, dg = c->g - g, db = c->b - b;
            unsigned d = (unsigned)(dr * dr + dg * dg + db * db);
            if (d < bestd) {
                bestd = d;
                best = i;
                if (!d) break;
            }
        }
        return (Uint32)best;
    }
    return (Uint32)(r >> f->Rloss) << f->Rshift | (Uint32)(g >> f->Gloss) << f->Gshift |
           (Uint32)(b >> f->Bloss) << f->Bshift | ((Uint32)(a >> f->Aloss) << f->Ashift & f->Amask);
}

Uint32 SDL_MapRGB(const SDL_PixelFormat *f, Uint8 r, Uint8 g, Uint8 b) {
    return SDL_MapRGBA(f, r, g, b, SDL_ALPHA_OPAQUE);
}

/* an n-bit channel (8 - loss bits) back to 8 bits, the top bits repeated */
static inline Uint8 expand(Uint32 v, int loss) {
    if (loss >= 8) return 0;
    Uint32 x = v << loss;
    return (Uint8)(loss <= 4 ? x | (v >> (8 - 2 * loss)) : x);
}

void SDL_GetRGB(Uint32 pixel, const SDL_PixelFormat *f, Uint8 *r, Uint8 *g, Uint8 *b) {
    if (f->palette) {
        const SDL_Color *c = &f->palette->colors[pixel & 0xff];
        *r = c->r;
        *g = c->g;
        *b = c->b;
        return;
    }
    Uint32 v;
    v = (pixel & f->Rmask) >> f->Rshift;
    *r = expand(v, f->Rloss);
    v = (pixel & f->Gmask) >> f->Gshift;
    *g = expand(v, f->Gloss);
    v = (pixel & f->Bmask) >> f->Bshift;
    *b = expand(v, f->Bloss);
}

static inline Uint32 get_pixel(const Uint8 *p, int bpp) {
    switch (bpp) {
    case 1: return *p;
    case 2: return *(const Uint16 *)p;
    case 3: return (Uint32)p[0] | (Uint32)p[1] << 8 | (Uint32)p[2] << 16;
    default: return *(const Uint32 *)p;
    }
}

static inline void put_pixel(Uint8 *p, int bpp, Uint32 v) {
    switch (bpp) {
    case 1: *p = (Uint8)v; break;
    case 2: *(Uint16 *)p = (Uint16)v; break;
    case 3: p[0] = (Uint8)v; p[1] = (Uint8)(v >> 8); p[2] = (Uint8)(v >> 16); break;
    default: *(Uint32 *)p = v; break;
    }
}

int SDL_FillRect(SDL_Surface *dst, SDL_Rect *dstrect, Uint32 color) {
    SDL_Rect r;
    if (dstrect) {
        if (!intersect(dstrect, &dst->clip_rect, &r)) {
            dstrect->w = dstrect->h = 0;
            return 0;
        }
        *dstrect = r;
    } else {
        r = dst->clip_rect;
    }
    int bpp = dst->format->BytesPerPixel;
    for (int y = 0; y < r.h; y++) {
        Uint8 *p = (Uint8 *)dst->pixels + (r.y + y) * dst->pitch + r.x * bpp;
        if (bpp == 1) {
            memset(p, (int)(color & 0xff), r.w);
        } else {
            for (int x = 0; x < r.w; x++, p += bpp) put_pixel(p, bpp, color);
        }
    }
    return 0;
}

/* both rects already clipped, the same size */
int SDL_LowerBlit(SDL_Surface *src, SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect) {
    int sb = src->format->BytesPerPixel, db = dst->format->BytesPerPixel;
    int w = srcrect->w, h = srcrect->h;
    int key = (src->flags & SDL_SRCCOLORKEY) != 0;
    Uint32 ck = src->format->colorkey;
    const Uint8 *sp = (const Uint8 *)src->pixels + srcrect->y * src->pitch + srcrect->x * sb;
    Uint8 *dp = (Uint8 *)dst->pixels + dstrect->y * dst->pitch + dstrect->x * db;
    int same = sb == db && src->format->Rmask == dst->format->Rmask &&
               src->format->Gmask == dst->format->Gmask && src->format->Bmask == dst->format->Bmask;
    if (sb == 1 && db == 1) same = 1; /* 8-bit: indices are copied as they are */
    for (int y = 0; y < h; y++, sp += src->pitch, dp += dst->pitch) {
        if (same && !key) {
            memmove(dp, sp, (size_t)w * sb);
        } else if (same && sb == 1) {
            for (int x = 0; x < w; x++)
                if (sp[x] != (Uint8)ck) dp[x] = sp[x];
        } else {
            const Uint8 *s = sp;
            Uint8 *d = dp;
            for (int x = 0; x < w; x++, s += sb, d += db) {
                Uint32 v = get_pixel(s, sb);
                if (key && v == ck) continue;
                if (!same) {
                    Uint8 r, g, b;
                    SDL_GetRGB(v, src->format, &r, &g, &b);
                    v = SDL_MapRGB(dst->format, r, g, b);
                }
                put_pixel(d, db, v);
            }
        }
    }
    return 0;
}

int SDL_UpperBlit(SDL_Surface *src, SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect) {
    SDL_Rect sr = srcrect ? *srcrect : (SDL_Rect){0, 0, (Uint16)src->w, (Uint16)src->h};
    SDL_Rect sfull = {0, 0, (Uint16)src->w, (Uint16)src->h};
    int dx = dstrect ? dstrect->x : 0, dy = dstrect ? dstrect->y : 0;
    /* clip the source to itself, moving the destination along */
    SDL_Rect c;
    if (!intersect(&sr, &sfull, &c)) goto none;
    dx += c.x - sr.x;
    dy += c.y - sr.y;
    sr = c;
    /* then the destination to its clip rect */
    SDL_Rect dr = {(Sint16)dx, (Sint16)dy, sr.w, sr.h};
    if (!intersect(&dr, &dst->clip_rect, &c)) goto none;
    sr.x = (Sint16)(sr.x + c.x - dr.x);
    sr.y = (Sint16)(sr.y + c.y - dr.y);
    sr.w = c.w;
    sr.h = c.h;
    if (dstrect) *dstrect = c;
    return SDL_LowerBlit(src, &sr, dst, &c);
none:
    if (dstrect) dstrect->w = dstrect->h = 0;
    return 0;
}

SDL_Surface *SDL_ConvertSurface(SDL_Surface *src, SDL_PixelFormat *fmt, Uint32 flags) {
    SDL_Surface *s = SDL_CreateRGBSurface(flags, src->w, src->h, fmt->BitsPerPixel, fmt->Rmask, fmt->Gmask,
                                          fmt->Bmask, fmt->Amask);
    if (!s) return NULL;
    if (fmt->palette && s->format->palette)
        memcpy(s->format->palette->colors, fmt->palette->colors,
               sizeof(SDL_Color) * (size_t)(fmt->palette->ncolors < 256 ? fmt->palette->ncolors : 256));
    Uint32 keyflags = src->flags & SDL_SRCCOLORKEY;
    src->flags &= ~(Uint32)SDL_SRCCOLORKEY; /* convert every pixel */
    SDL_Rect r = {0, 0, (Uint16)src->w, (Uint16)src->h};
    SDL_Rect d = r;
    SDL_LowerBlit(src, &r, s, &d);
    src->flags |= keyflags;
    if (keyflags) SDL_SetColorKey(s, SDL_SRCCOLORKEY, src->format->colorkey);
    return s;
}

SDL_Surface *SDL_DisplayFormat(SDL_Surface *surface) {
    return screen ? SDL_ConvertSurface(surface, screen->format, 0) : NULL;
}
SDL_Surface *SDL_DisplayFormatAlpha(SDL_Surface *surface) { return SDL_DisplayFormat(surface); }

int SDL_SaveBMP_RW(SDL_Surface *surface, SDL_RWops *dst, int freedst) {
    (void)surface;
    if (freedst && dst) SDL_RWclose(dst);
    return SDL_SetError("SDL_SaveBMP not supported");
}

/* ---- the screen ----------------------------------------------------- */

static SDL_VideoInfo video_info;

int SDL_VideoInit(const char *driver_name, Uint32 flags) {
    (void)driver_name;
    (void)flags;
    return 0;
}
void SDL_VideoQuit(void) {}
char *SDL_VideoDriverName(char *namebuf, int maxlen) {
    SDL_strlcpy(namebuf, "frank", (size_t)maxlen);
    return namebuf;
}

SDL_Surface *SDL_GetVideoSurface(void) { return screen; }

const SDL_VideoInfo *SDL_GetVideoInfo(void) {
    if (!video_info.vfmt) {
        static SDL_PixelFormat f8;
        f8.BitsPerPixel = 8;
        f8.BytesPerPixel = 1;
        video_info.vfmt = &f8;
        video_info.current_w = 640;
        video_info.current_h = 480;
    }
    if (screen) {
        video_info.vfmt = screen->format;
        video_info.current_w = screen->w;
        video_info.current_h = screen->h;
    }
    return &video_info;
}

int SDL_VideoModeOK(int width, int height, int bpp, Uint32 flags) {
    (void)flags;
    return (width == 640 && height == 480) ? 8 : (bpp ? 0 : 0);
}

SDL_Rect **SDL_ListModes(SDL_PixelFormat *format, Uint32 flags) {
    (void)format;
    (void)flags;
    static SDL_Rect mode = {0, 0, 640, 480};
    static SDL_Rect *modes[] = {&mode, NULL};
    return modes;
}

SDL_Surface *SDL_SetVideoMode(int width, int height, int bpp, Uint32 flags) {
    (void)bpp;
    if (screen) {
        if (screen->w == width && screen->h == height) {
            screen->flags = (flags | SDL_PREALLOC | SDL_HWPALETTE) & ~(Uint32)SDL_SRCCOLORKEY;
            return screen;
        }
        SDL_SetError("only one video mode");
        return NULL;
    }
    Uint8 *pixels = plat_video_init(width, height);
    if (!pixels) {
        SDL_SetError("no %dx%d video mode", width, height);
        return NULL;
    }
    screen = SDL_CreateRGBSurfaceFrom(pixels, width, height, 8, width, 0, 0, 0, 0);
    if (!screen) return NULL;
    screen->flags = flags | SDL_PREALLOC | SDL_HWPALETTE;
    return screen;
}

int SDL_Flip(SDL_Surface *s) {
    if (s == screen && screen) {
        Uint8 *next = plat_video_flip();
        if (next) screen->pixels = next;
    }
    return 0;
}

void SDL_UpdateRects(SDL_Surface *s, int numrects, SDL_Rect *rects) {
    (void)numrects;
    (void)rects;
    SDL_Flip(s);
}

void SDL_UpdateRect(SDL_Surface *s, Sint32 x, Sint32 y, Uint32 w, Uint32 h) {
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    SDL_Flip(s);
}

int SDL_SetPalette(SDL_Surface *surface, int flags, SDL_Color *colors, int firstcolor, int ncolors) {
    SDL_Palette *pal = surface->format->palette;
    if (!pal) return 0;
    if (firstcolor < 0) firstcolor = 0;
    if (firstcolor + ncolors > pal->ncolors) ncolors = pal->ncolors - firstcolor;
    if (ncolors <= 0) return 1;
    if (pal->colors + firstcolor != colors)
        memmove(pal->colors + firstcolor, colors, (size_t)ncolors * sizeof(SDL_Color));
    if (surface == screen && (flags & SDL_PHYSPAL))
        plat_video_set_palette((const uint8_t *)(pal->colors + firstcolor), firstcolor, ncolors);
    return 1;
}

int SDL_SetColors(SDL_Surface *surface, SDL_Color *colors, int firstcolor, int ncolors) {
    return SDL_SetPalette(surface, SDL_LOGPAL | SDL_PHYSPAL, colors, firstcolor, ncolors);
}

void SDL_WM_SetCaption(const char *title, const char *icon) {
    (void)title;
    (void)icon;
}
void SDL_WM_GetCaption(char **title, char **icon) {
    if (title) *title = (char *)"Diablo";
    if (icon) *icon = (char *)"Diablo";
}
void SDL_WM_SetIcon(SDL_Surface *icon, Uint8 *mask) {
    (void)icon;
    (void)mask;
}
int SDL_WM_IconifyWindow(void) { return 0; }
int SDL_WM_ToggleFullScreen(SDL_Surface *surface) {
    (void)surface;
    return 0;
}
SDL_GrabMode SDL_WM_GrabInput(SDL_GrabMode mode) { return mode == SDL_GRAB_QUERY ? SDL_GRAB_ON : mode; }

/* ---- mouse and keyboard state --------------------------------------- */

static int mouse_x, mouse_y;
static Uint8 mouse_buttons;
static Uint8 key_state[SDLK_LAST];
static SDLMod mod_state;
static int screen_w = 640, screen_h = 480;

Uint8 SDL_GetMouseState(int *x, int *y) {
    if (x) *x = mouse_x;
    if (y) *y = mouse_y;
    return mouse_buttons;
}

Uint8 SDL_GetRelativeMouseState(int *x, int *y) {
    if (x) *x = 0;
    if (y) *y = 0;
    return mouse_buttons;
}

void SDL_WarpMouse(Uint16 x, Uint16 y) { FSDL_MouseMotion(x, y); }

struct SDL_Cursor {
    int dummy;
};
static SDL_Cursor the_cursor;
SDL_Cursor *SDL_CreateCursor(Uint8 *data, Uint8 *mask, int w, int h, int hot_x, int hot_y) {
    (void)data; (void)mask; (void)w; (void)h; (void)hot_x; (void)hot_y;
    return &the_cursor;
}
void SDL_SetCursor(SDL_Cursor *cursor) { (void)cursor; }
SDL_Cursor *SDL_GetCursor(void) { return &the_cursor; }
void SDL_FreeCursor(SDL_Cursor *cursor) { (void)cursor; }
int SDL_ShowCursor(int toggle) {
    (void)toggle;
    return SDL_DISABLE; /* the game draws its own cursor */
}

static int unicode_on;
int SDL_EnableUNICODE(int enable) {
    int old = unicode_on;
    if (enable >= 0) unicode_on = enable;
    return old;
}
int SDL_EnableKeyRepeat(int delay, int interval) {
    (void)delay;
    (void)interval;
    return 0;
}
Uint8 *SDL_GetKeyState(int *numkeys) {
    if (numkeys) *numkeys = SDLK_LAST;
    return key_state;
}
SDLMod SDL_GetModState(void) { return mod_state; }
void SDL_SetModState(SDLMod modstate) { mod_state = modstate; }
char *SDL_GetKeyName(SDLKey key) {
    static char name[8];
    if (key >= 32 && key < 127) {
        name[0] = (char)key;
        name[1] = 0;
    } else {
        snprintf(name, sizeof(name), "#%d", (int)key);
    }
    return name;
}

/* ---- joystick: none ------------------------------------------------- */

int SDL_NumJoysticks(void) { return 0; }
const char *SDL_JoystickName(int device_index) {
    (void)device_index;
    return NULL;
}
SDL_Joystick *SDL_JoystickOpen(int device_index) {
    (void)device_index;
    SDL_SetError("no joystick");
    return NULL;
}
int SDL_JoystickOpened(int device_index) {
    (void)device_index;
    return 0;
}
int SDL_JoystickIndex(SDL_Joystick *j) { (void)j; return -1; }
int SDL_JoystickNumAxes(SDL_Joystick *j) { (void)j; return 0; }
int SDL_JoystickNumBalls(SDL_Joystick *j) { (void)j; return 0; }
int SDL_JoystickNumHats(SDL_Joystick *j) { (void)j; return 0; }
int SDL_JoystickNumButtons(SDL_Joystick *j) { (void)j; return 0; }
void SDL_JoystickUpdate(void) {}
int SDL_JoystickEventState(int state) { (void)state; return 0; }
Sint16 SDL_JoystickGetAxis(SDL_Joystick *j, int a) { (void)j; (void)a; return 0; }
Uint8 SDL_JoystickGetHat(SDL_Joystick *j, int h) { (void)j; (void)h; return 0; }
Uint8 SDL_JoystickGetButton(SDL_Joystick *j, int b) { (void)j; (void)b; return 0; }
void SDL_JoystickClose(SDL_Joystick *j) { (void)j; }

/* ---- events --------------------------------------------------------- */

#define QUEUE 128 /* power of two */
#ifdef PICO_ON_DEVICE
static SDL_Event queue[QUEUE] __attribute__((section(".psram_bss"))); /* SRAM is short */
#else
static SDL_Event queue[QUEUE];
#endif
static unsigned q_head, q_tail; /* read at head, write at tail */
/* the mouse as far as the game has been told (the motions taken from the
 * queue); mouse_x, mouse_y are ahead of it by what is still queued */
static int seen_x, seen_y;
void FSDL_MouseNow(int *x, int *y, int *seenx, int *seeny) {
    *x = mouse_x;
    *y = mouse_y;
    *seenx = seen_x;
    *seeny = seen_y;
}
static void mouse_seen(const SDL_Event *e) {
    if (e->type == SDL_MOUSEMOTION) seen_x = e->motion.x, seen_y = e->motion.y;
}
static Uint8 event_enabled[SDL_NUMEVENTS] = {
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

unsigned dx_ev_pushed_user, dx_ev_dropped, dx_ev_taken_user; /* the level changes' events ("level" reports them) */
int SDL_PushEvent(SDL_Event *event) {
    if (event->type >= SDL_USEREVENT) dx_ev_pushed_user++;
    if (event->type < SDL_NUMEVENTS && !event_enabled[event->type]) {
        dx_ev_dropped++;
        return 0;
    }
    if (q_tail - q_head >= QUEUE) {
        dx_ev_dropped++;
        return -1;
    }
    queue[q_tail & (QUEUE - 1)] = *event;
    q_tail++;
    return 0;
}

void SDL_PumpEvents(void) { plat_pump_events(); }

int SDL_PollEvent(SDL_Event *event) {
    if (q_head == q_tail) plat_pump_events();
    if (q_head == q_tail) return 0;
    if (event) {
        *event = queue[q_head & (QUEUE - 1)];
        q_head++;
        mouse_seen(event);
        if (event->type >= SDL_USEREVENT) dx_ev_taken_user++;
    }
    return 1;
}

int SDL_WaitEvent(SDL_Event *event) {
    while (!SDL_PollEvent(event)) plat_delay_ms(1);
    return 1;
}

int SDL_PeepEvents(SDL_Event *events, int numevents, SDL_eventaction action, Uint32 mask) {
    int n = 0;
    if (action == SDL_ADDEVENT) {
        for (; n < numevents; n++)
            if (SDL_PushEvent(&events[n]) < 0) break;
        return n;
    }
    /* peek / get: the matching events from the head on */
    for (unsigned i = q_head; i != q_tail && n < numevents;) {
        SDL_Event *e = &queue[i & (QUEUE - 1)];
        if (mask & SDL_EVENTMASK(e->type)) {
            events[n++] = *e;
            if (action == SDL_GETEVENT) {
                mouse_seen(e);
                /* close the gap */
                for (unsigned j = i; j + 1 != q_tail; j++) queue[j & (QUEUE - 1)] = queue[(j + 1) & (QUEUE - 1)];
                q_tail--;
                continue;
            }
        }
        i++;
    }
    return n;
}

Uint8 SDL_EventState(Uint8 type, int state) {
    if (type >= SDL_NUMEVENTS) return SDL_IGNORE;
    Uint8 old = event_enabled[type];
    if (state != SDL_QUERY) event_enabled[type] = (Uint8)(state == SDL_ENABLE);
    return old;
}

Uint8 SDL_GetAppState(void) { return SDL_APPMOUSEFOCUS | SDL_APPINPUTFOCUS | SDL_APPACTIVE; }

static SDLMod mod_for(SDLKey sym) {
    switch (sym) {
    case SDLK_LSHIFT: return KMOD_LSHIFT;
    case SDLK_RSHIFT: return KMOD_RSHIFT;
    case SDLK_LCTRL: return KMOD_LCTRL;
    case SDLK_RCTRL: return KMOD_RCTRL;
    case SDLK_LALT: return KMOD_LALT;
    case SDLK_RALT: return KMOD_RALT;
    case SDLK_LSUPER: return KMOD_LMETA;
    case SDLK_RSUPER: return KMOD_RMETA;
    default: return KMOD_NONE;
    }
}

void FSDL_KeyEvent(SDLKey sym, int down, Uint16 unicode) {
    if ((unsigned)sym >= SDLK_LAST) return;
    SDLMod m = mod_for(sym);
    if (m) mod_state = (SDLMod)(down ? (mod_state | m) : (mod_state & ~m));
    if (sym == SDLK_CAPSLOCK && down) mod_state = (SDLMod)(mod_state ^ KMOD_CAPS);
    key_state[sym] = (Uint8)(down != 0);
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.sym = sym;
    e.key.keysym.mod = mod_state;
    e.key.keysym.scancode = (Uint8)sym;
    e.key.keysym.unicode = (down && unicode_on) ? unicode : 0;
    SDL_PushEvent(&e);
}

void FSDL_MouseMotion(int x, int y) {
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (screen) {
        screen_w = screen->w;
        screen_h = screen->h;
    }
    if (x >= screen_w) x = screen_w - 1;
    if (y >= screen_h) y = screen_h - 1;
    if (x == mouse_x && y == mouse_y) return;
    if (q_head != q_tail) {
        /* the last event waiting is a motion too: one event for both (the
         * mouse is read many times a frame, the queue emptied once) */
        SDL_Event *l = &queue[(q_tail - 1) & (QUEUE - 1)];
        if (l->type == SDL_MOUSEMOTION && l->motion.state == mouse_buttons) {
            l->motion.xrel = (Sint16)(l->motion.xrel + x - mouse_x);
            l->motion.yrel = (Sint16)(l->motion.yrel + y - mouse_y);
            l->motion.x = (Uint16)x;
            l->motion.y = (Uint16)y;
            mouse_x = x;
            mouse_y = y;
            return;
        }
    }
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_MOUSEMOTION;
    e.motion.state = mouse_buttons;
    e.motion.xrel = (Sint16)(x - mouse_x);
    e.motion.yrel = (Sint16)(y - mouse_y);
    e.motion.x = (Uint16)x;
    e.motion.y = (Uint16)y;
    mouse_x = x;
    mouse_y = y;
    SDL_PushEvent(&e);
}

void FSDL_MouseMotionRel(int dx, int dy) { FSDL_MouseMotion(mouse_x + dx, mouse_y + dy); }

void FSDL_MouseButton(int button, int down) {
    if (button < 1 || button > 7) return;
    if (button <= 3) {
        if (down)
            mouse_buttons |= (Uint8)SDL_BUTTON(button);
        else
            mouse_buttons &= (Uint8)~SDL_BUTTON(button);
    }
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    e.button.button = (Uint8)button;
    e.button.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.button.x = (Uint16)mouse_x;
    e.button.y = (Uint16)mouse_y;
    SDL_PushEvent(&e);
}

void FSDL_Quit(void) {
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    e.type = SDL_QUIT;
    SDL_PushEvent(&e);
}

/* ---- threads: run inline; mutexes do nothing ------------------------ */

struct SDL_Thread {
    int status;
};
struct SDL_mutex {
    int depth;
};
struct SDL_cond {
    int dummy;
};

SDL_Thread *SDL_CreateThread(int(SDLCALL *fn)(void *), void *data) {
    /* only multiplayer starts threads; run the body at once */
    SDL_Thread *t = (SDL_Thread *)calloc(1, sizeof(SDL_Thread));
    if (t) t->status = fn(data);
    return t;
}
Uint32 SDL_ThreadID(void) { return 1; }
Uint32 SDL_GetThreadID(SDL_Thread *thread) { return thread ? 2 : 1; }
void SDL_WaitThread(SDL_Thread *thread, int *status) {
    if (status) *status = thread ? thread->status : 0;
    free(thread);
}
void SDL_KillThread(SDL_Thread *thread) { free(thread); }

SDL_mutex *SDL_CreateMutex(void) { return (SDL_mutex *)calloc(1, sizeof(SDL_mutex)); }
int SDL_mutexP(SDL_mutex *m) {
    if (m) m->depth++;
    return 0;
}
int SDL_mutexV(SDL_mutex *m) {
    if (m && m->depth) m->depth--;
    return 0;
}
void SDL_DestroyMutex(SDL_mutex *m) { free(m); }
SDL_cond *SDL_CreateCond(void) { return (SDL_cond *)calloc(1, sizeof(SDL_cond)); }
void SDL_DestroyCond(SDL_cond *c) { free(c); }
int SDL_CondSignal(SDL_cond *c) { (void)c; return 0; }
int SDL_CondBroadcast(SDL_cond *c) { (void)c; return 0; }
int SDL_CondWait(SDL_cond *c, SDL_mutex *m) { (void)c; (void)m; return 0; }
int SDL_CondWaitTimeout(SDL_cond *c, SDL_mutex *m, Uint32 ms) {
    (void)c; (void)m; (void)ms;
    return SDL_MUTEX_TIMEDOUT;
}
