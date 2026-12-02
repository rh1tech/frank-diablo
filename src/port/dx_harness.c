/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The test harness: input and game commands from the console (the board's
 * "~C LINE~") or a script (the host). Shared by both, so a script tried on
 * the host runs the same on the board.
 *
 *   key NAME [down|up|tap]   a key (SDL 1.2 names: a, 1, return, escape,
 *                            space, f1, up, lshift, ... or a number)
 *   type TEXT                tap the characters of TEXT
 *   mouse X Y                move the pointer (640x480 screen pixels)
 *   click X Y [l|r]          move, press and release a button there
 *   hold X Y [l|r] MS        the same, released after MS
 *   shot FILE                save the screen (host: PPM; board: over CDC)
 *   fps                      frame statistics since the last "fps"
 * Anything else goes to dx_game_command (src/port/dx_game.cpp): level
 * jumps, cheats, positions.
 */

#include "dx_harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "SDL.h"
#include "plat.h"

/* ---- pending releases ----------------------------------------------- */

#define PENDING 16
static struct {
    uint32_t at_ms;
    int is_mouse;
    int code; /* SDLKey or mouse button */
} pending[PENDING];
static int npending;

static void release_later(int is_mouse, int code, uint32_t ms) {
    if (npending == PENDING) {
        /* full: release now */
        if (is_mouse)
            FSDL_MouseButton(code, 0);
        else
            FSDL_KeyEvent((SDLKey)code, 0, 0);
        return;
    }
    pending[npending].at_ms = plat_ticks_ms() + ms;
    pending[npending].is_mouse = is_mouse;
    pending[npending].code = code;
    npending++;
}

void dx_harness_poll(void) {
    uint32_t now = plat_ticks_ms();
    for (int i = 0; i < npending;) {
        if ((int32_t)(now - pending[i].at_ms) >= 0) {
            if (pending[i].is_mouse)
                FSDL_MouseButton(pending[i].code, 0);
            else
                FSDL_KeyEvent((SDLKey)pending[i].code, 0, 0);
            pending[i] = pending[--npending];
        } else {
            i++;
        }
    }
}

/* ---- frame statistics ------------------------------------------------ */

static uint32_t stat_frames, stat_t0, stat_worst, stat_last;
static uint32_t total_frames;

__attribute__((weak)) void dx_game_frame(void) {}

void dx_harness_frame(uint32_t frame) {
    (void)frame;
    dx_game_frame();
    uint32_t now = plat_ticks_ms();
    total_frames++;
    if (stat_last) {
        uint32_t dt = now - stat_last;
        if (dt > stat_worst) stat_worst = dt;
    }
    stat_last = now;
    stat_frames++;
}

uint32_t dx_harness_total_frames(void) { return total_frames; }

static void print_fps(void) {
    uint32_t now = plat_ticks_ms();
    uint32_t dt = now - stat_t0;
    if (dt && stat_frames)
        printf("FPS %lu.%01lu (%lu frames in %lu ms, worst %lu ms)\n",
               (unsigned long)(stat_frames * 1000u / dt), (unsigned long)(stat_frames * 10000u / dt % 10),
               (unsigned long)stat_frames, (unsigned long)dt, (unsigned long)stat_worst);
    else
        printf("FPS - (no frames)\n");
    stat_frames = 0;
    stat_worst = 0;
    stat_t0 = now;
}

/* ---- key names --------------------------------------------------------- */

static const struct {
    const char *name;
    SDLKey key;
} names[] = {
    {"backspace", SDLK_BACKSPACE}, {"tab", SDLK_TAB}, {"return", SDLK_RETURN}, {"enter", SDLK_RETURN},
    {"escape", SDLK_ESCAPE}, {"esc", SDLK_ESCAPE}, {"space", SDLK_SPACE}, {"delete", SDLK_DELETE},
    {"up", SDLK_UP}, {"down", SDLK_DOWN}, {"left", SDLK_LEFT}, {"right", SDLK_RIGHT},
    {"insert", SDLK_INSERT}, {"home", SDLK_HOME}, {"end", SDLK_END}, {"pageup", SDLK_PAGEUP},
    {"pagedown", SDLK_PAGEDOWN}, {"lshift", SDLK_LSHIFT}, {"rshift", SDLK_RSHIFT},
    {"lctrl", SDLK_LCTRL}, {"rctrl", SDLK_RCTRL}, {"lalt", SDLK_LALT}, {"ralt", SDLK_RALT},
    {"pause", SDLK_PAUSE}, {"print", SDLK_PRINT}, {"capslock", SDLK_CAPSLOCK},
    {"minus", SDLK_MINUS}, {"equals", SDLK_EQUALS}, {"plus", SDLK_PLUS},
    {"kp_plus", SDLK_KP_PLUS}, {"kp_minus", SDLK_KP_MINUS},
};

int dx_harness_key_code(const char *name) {
    if (!name || !*name) return -1;
    if (!name[1]) {
        char c = name[0];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        return (unsigned char)c;
    }
    if ((name[0] == 'f' || name[0] == 'F') && name[1] >= '1' && name[1] <= '9') {
        int n = atoi(name + 1);
        if (n >= 1 && n <= 15) return SDLK_F1 + n - 1;
    }
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcasecmp(name, names[i].name)) return names[i].key;
    char *end;
    long v = strtol(name, &end, 0);
    if (!*end && v > 0 && v < SDLK_LAST) return (int)v;
    return -1;
}

static void tap_key(int code, Uint16 unicode) {
    FSDL_KeyEvent((SDLKey)code, 1, unicode);
    release_later(0, code, 40);
}

static int button_code(const char *s) {
    if (!s || !*s || s[0] == 'l' || s[0] == 'L') return SDL_BUTTON_LEFT;
    if (s[0] == 'r' || s[0] == 'R') return SDL_BUTTON_RIGHT;
    if (s[0] == 'm' || s[0] == 'M') return SDL_BUTTON_MIDDLE;
    return SDL_BUTTON_LEFT;
}

__attribute__((weak)) int dx_game_command(const char *line) {
    (void)line;
    return 0;
}

__attribute__((weak)) int dx_save_ppm(const char *path) {
    (void)path;
    printf("ERR shot not supported\n");
    return -1;
}

int dx_harness_command(const char *line) {
    char a[64] = "", b[64] = "";
    int x, y, ms;
    while (*line == ' ') line++;
    if (!strncmp(line, "key ", 4)) {
        if (sscanf(line + 4, "%63s %63s", a, b) < 1) goto bad;
        int code = dx_harness_key_code(a);
        if (code < 0) goto bad;
        if (!strcmp(b, "down"))
            FSDL_KeyEvent((SDLKey)code, 1, (code < 128) ? (Uint16)code : 0);
        else if (!strcmp(b, "up"))
            FSDL_KeyEvent((SDLKey)code, 0, 0);
        else
            tap_key(code, (code < 128) ? (Uint16)code : 0);
        printf("OK\n");
        return 1;
    }
    if (!strncmp(line, "type ", 5)) {
        /* one character per 50 ms: menus read one key a frame */
        uint32_t when = 0;
        for (const char *p = line + 5; *p; p++, when += 60) {
            char c = *p;
            int code = (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : (unsigned char)c;
            FSDL_KeyEvent((SDLKey)code, 1, (Uint16)(unsigned char)c);
            release_later(0, code, when + 30);
            if (p[1]) plat_delay_ms(60);
            dx_harness_poll();
        }
        printf("OK\n");
        return 1;
    }
    if (sscanf(line, "mouse %d %d", &x, &y) == 2) {
        FSDL_MouseMotion(x, y);
        printf("OK\n");
        return 1;
    }
    if (sscanf(line, "click %d %d %63s", &x, &y, a) >= 2) {
        int btn = button_code(a);
        FSDL_MouseMotion(x, y);
        FSDL_MouseButton(btn, 1);
        release_later(1, btn, 60);
        printf("OK\n");
        return 1;
    }
    if (sscanf(line, "hold %d %d %63s %d", &x, &y, a, &ms) == 4) {
        int btn = button_code(a);
        FSDL_MouseMotion(x, y);
        FSDL_MouseButton(btn, 1);
        release_later(1, btn, (uint32_t)ms);
        printf("OK\n");
        return 1;
    }
    if (sscanf(line, "shot %63s", a) == 1) {
        dx_save_ppm(a);
        return 1;
    }
    if (!strcmp(line, "fps")) {
        print_fps();
        return 1;
    }
    if (dx_game_command(line)) return 1;
bad:
    printf("ERR %s\n", line);
    return 0;
}
