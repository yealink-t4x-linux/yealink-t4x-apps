// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * dg_t48.c: what the Doom engine needs from this phone.
 *
 * Doom draws 320 x 200 in 256 colours. Each frame is expanded through the
 * palette the engine has just set and doubled to 640 x 400, centred in the
 * shell's flip buffer (80, 40). A flip shows the whole picture at the next
 * refresh, so the bars and the picture never tear. On a shell too old to
 * flip, the same picture goes into the shared screen and a DAMAGE box has
 * the shell copy it, which can tear.
 *
 * Keys come from the shell's events, timed by its clock. PAUSE stops the
 * flips and asks to be frozen; RESUME starts them again.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "doomkeys.h"
#include "doomgeneric.h"
#include "i_video.h"
#include "t48.h"
#include "sound.h"

#define PIC_W 640
#define PIC_H 400
#define SRC_W 320
#define SRC_H 200

static t48_surface *screen;
static t48_surface *flip_draw;   /* the buffer being drawn, or NULL: this shell cannot flip */
static int paused;

/* every buffer this app has drawn in, so its bars are cleared once */
static const uint32_t *known[8];
static int nknown;

static uint32_t palette[256];

/* ---------- keys ---------- */

#define QN 128
static unsigned char qkey[QN], qdown[QN];
static int qhead, qtail;
static unsigned char held[256];   /* keys Doom has been told are down */

static void push(unsigned char key, int down)
{
    int next = (qtail + 1) % QN;
    if (next == qhead) return;   /* full: the oldest is lost */
    qkey[qtail] = key;
    qdown[qtail] = (unsigned char)down;
    qtail = next;
    held[key] = (unsigned char)down;
}

/* Doom's own key codes: i_input passes them through as they are. OK also
 * sends Enter, so it chooses in Doom's menus as well as firing. A question
 * that wants Y or N (quit, a skill beyond the first) gets a Y from the
 * release of a second OK: the first press puts the question up, and Enter is
 * ignored while it waits. A press of its own rather than a key held down. */
extern boolean messageNeedsInput;
static int ok_prompt;   /* a question was up when OK went down */

static void map_key(int key, int down)
{
    unsigned char k = 0, second = 0;

    switch (key) {
    case T48_KEY_UP: k = KEY_UPARROW; break;
    case T48_KEY_DOWN: k = KEY_DOWNARROW; break;
    case T48_KEY_LEFT: k = KEY_LEFTARROW; break;
    case T48_KEY_RIGHT: k = KEY_RIGHTARROW; break;
    case T48_KEY_OK:
        if (down) ok_prompt = messageNeedsInput;
        k = KEY_ENTER; second = KEY_FIRE;
        break;
    case T48_KEY_BACK: k = KEY_ESCAPE; break;
    case T48_KEY_STAR: k = KEY_USE; break;
    case T48_KEY_HASH: k = KEY_TAB; break;
    case '0': k = KEY_RALT; break;      /* strafe */
    case '1': case '2': case '3': case '4': case '5': case '6': case '7':
        k = (unsigned char)key; break; /* weapons */
    case '8': k = KEY_RSHIFT; break;   /* run */
    default: return;
    }
    push(k, down);
    if (second) push(second, down);
    if (!down && key == T48_KEY_OK && ok_prompt && messageNeedsInput) {
        push('y', 1);
        push('y', 0);
    }
}

static void handle(const t48_event *ev)
{
    switch (ev->type) {
    case T48_EV_KEY:
        map_key(ev->key, ev->state);
        break;
    case T48_EV_PAUSE:
        /* every key is up while we are off the screen: tell Doom so, so that
         * a direction held at a call does not keep the player walking */
        for (int i = 0; i < 256; i++)
            if (held[i]) push((unsigned char)i, 0);
        paused = 1;
        t48_paused();
        break;
    case T48_EV_RESUME:
        paused = 0;
        break;
    case T48_EV_QUIT:
        exit(0);
    }
}

/* Take what has come. With timeout_ms, wait that long for the first. */
static void pump(int timeout_ms)
{
    t48_event ev;
    int r = t48_poll(&ev, timeout_ms);
    while (r > 0) {
        handle(&ev);
        r = t48_poll(&ev, 0);
    }
    if (r < 0) exit(0);
}

/* ---------- the picture ---------- */

static void clear_once(t48_surface *s)
{
    int i;
    for (i = 0; i < nknown; i++)
        if (known[i] == s->px) return;
    if (i < 8) known[nknown++] = s->px;
    for (int y = 0; y < s->h; y++)
        memset(s->px + (size_t)y * s->stride, 0, (size_t)s->w * 4);
}

/* 320 x 200 palette pixels, every one drawn twice across and twice down,
 * centred in s. */
static void draw_frame(t48_surface *s, const unsigned char *src)
{
    int ox = (s->w - PIC_W) / 2, oy = (s->h - PIC_H) / 2;
    uint32_t *base = s->px + (size_t)oy * s->stride + ox;

    for (int y = 0; y < SRC_H; y++) {
        const unsigned char *in = src + y * SRC_W;
        uint32_t *out = base + (size_t)(2 * y) * s->stride;
        uint32_t *row1 = out + s->stride;
        for (int x = 0; x < SRC_W; x++) {
            uint32_t c = palette[in[x]];
            out[2 * x] = c;
            out[2 * x + 1] = c;
            row1[2 * x] = c;
            row1[2 * x + 1] = c;
        }
    }
}

static void update_palette(void)
{
    if (!palette_changed) return;
    for (int i = 0; i < 256; i++)
        palette[i] = (uint32_t)colors[i].r << 16 | (uint32_t)colors[i].g << 8 | colors[i].b;
    palette_changed = false;
}

/* ---------- the engine's side ---------- */

void DG_Init(void)
{
    screen = t48_screen();
    flip_draw = t48_flip_start();
    if (!flip_draw) {
        memset(screen->px, 0, (size_t)screen->w * screen->h * 4);
        t48_damage_all();
    }
}

void DG_DrawFrame(void)
{
    static long long stat_at, stat_draw_us;
    static unsigned stat_frames;
    t48_surface *s;
    long long t0, now;

    if (paused) return;
    update_palette();
    t0 = t48_now_us();
    if (flip_draw) {
        s = flip_draw;
        clear_once(s);
        draw_frame(s, DG_ScreenBuffer);
        stat_draw_us += t48_now_us() - t0;
        flip_draw = t48_flip();
    } else {
        s = screen;
        draw_frame(s, DG_ScreenBuffer);
        t48_damage((s->w - PIC_W) / 2, (s->h - PIC_H) / 2, PIC_W, PIC_H);
        stat_draw_us += t48_now_us() - t0;
    }
    sound_feed();

    /* how the phone is keeping up: a line every 30 s in the shell's log */
    stat_frames++;
    now = t48_now_us();
    if (!stat_at) stat_at = now;
    if (now - stat_at >= 30000000) {
        double secs = (double)(now - stat_at) / 1e6;
        printf("doom: %.1f frames a second, %.1f ms drawing, sound queued %d, dry %u, playing %d\n",
               stat_frames / secs, stat_draw_us / 1000.0 / stat_frames,
               t48_sound_queued(), t48_sound_dry(), t48_sound_playing());
        stat_at = now;
        stat_draw_us = 0;
        stat_frames = 0;
    }
}

void DG_SleepMs(uint32_t ms)
{
    if (paused) {
        while (paused) pump(-1);
        return;
    }
    pump(ms ? (int)ms : 1);
    sound_feed();
}

/* Doom multiplies this by its tic rate in a 32-bit int, so it must count
 * from when the engine started, not from the phone's boot. */
uint32_t DG_GetTicksMs(void)
{
    static long long base;
    long long now = t48_now_ms();
    if (!base) base = now;
    return (uint32_t)(now - base);
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    if (qhead == qtail) pump(0);
    if (qhead == qtail) return 0;
    *pressed = qdown[qhead];
    *key = qkey[qhead];
    qhead = (qhead + 1) % QN;
    return 1;
}

void DG_SetWindowTitle(const char *title)
{
    (void)title;
}
