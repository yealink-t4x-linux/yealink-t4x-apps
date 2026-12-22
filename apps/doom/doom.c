// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * doom: Doom on the phone. A list of the WADs it can find (the Freedoom
 * that comes with it, the data folder, a USB stick), a page of controls,
 * then the engine on the whole screen: 320 x 200 doubled to 640 x 400 in
 * the middle, flipped whole at the screen's refresh.
 *
 * The engine is doomgeneric in engine/; dg_t48.c is what it needs from the
 * phone. Nothing here draws while Doom runs: the engine has the screen.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "t48.h"
#include "game.h"
#include "wads.h"

#define TH t48_theme_now()
#define MAX_WADS 64
#define ROW_H 60
#define LIST_X 16
#define LIST_Y 54
#define VISIBLE 5

enum { M_LIST, M_CONTROLS, M_BUSY };

static t48_surface *s;
static doom_wad wads[MAX_WADS];
static int nwads, sel, top;
static int mode = M_LIST;
static char notice[96];
static int notice_bad;
static int busy_permille;
static const char *busy_what;
static const char *busy_note;
static int busy_keep;

static const char *data_dir(void)
{
    const char *d = getenv("T48_APP_DATA");
    return d && *d ? d : ".";
}

/* ---------- what was played last ---------- */

static void last_path(char *out, size_t n)
{
    snprintf(out, n, "%s/doom.last", data_dir());
}

static void read_last(char *out, size_t n)
{
    char path[400];
    FILE *f;
    out[0] = 0;
    last_path(path, sizeof path);
    if (!(f = fopen(path, "r"))) return;
    if (!fgets(out, (int)n, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\r\n")] = 0;
}

static void write_last(const char *path)
{
    char file[400];
    FILE *f;
    last_path(file, sizeof file);
    if ((f = fopen(file, "w"))) {
        fprintf(f, "%s\n", path);
        fclose(f);
    }
}

/* ---------- the list ---------- */

/* Look again; a USB stick may have come or gone. 1 if the list changed. */
static int rescan(void)
{
    doom_wad found[MAX_WADS];
    int n = wads_scan(found, MAX_WADS);
    int same = n == nwads;
    char was[320] = "";
    int was_controls = sel == nwads;

    for (int i = 0; i < n && same; i++) same = !strcmp(found[i].path, wads[i].path);
    if (same) return 0;
    if (sel < nwads) snprintf(was, sizeof was, "%s", wads[sel].path);
    memcpy(wads, found, sizeof wads);
    nwads = n;
    sel = nwads;
    for (int i = 0; i < n; i++)
        if (!strcmp(wads[i].path, was)) sel = i;
    if (!was[0] && !was_controls) sel = nwads ? 0 : nwads;
    if (sel > nwads) sel = nwads;
    return 1;
}

static void draw_list(void)
{
    int rows = nwads + 1;
    int w = s->w - 2 * LIST_X;
    int y = LIST_Y + (nwads ? 0 : 20);

    if (sel < top) top = sel;
    if (sel >= top + VISIBLE) top = sel - VISIBLE + 1;
    if (top > rows - VISIBLE) top = rows > VISIBLE ? rows - VISIBLE : 0;

    t48_ui_clear(s, TH->bg);
    t48_ui_header(s, "Doom", 0, 0);

    if (!nwads) {
        t48_text_centre(s, s->w / 2, y + 40, &t48_font_head, TH->text, "No WADs");
        t48_text_centre(s, s->w / 2, y + 100, &t48_font_normal, TH->dim,
                        "Put doom.wad, doom2.wad or freedoom1.wad in the data folder,");
        t48_text_centre(s, s->w / 2, y + 128, &t48_font_normal, TH->dim,
                        "or on a USB stick, and it appears here.");
        y += 180;
    }

    for (int i = top; i < rows && i < top + VISIBLE; i++) {
        int ry = y + (i - top) * ROW_H + (i == nwads && nwads ? 14 : 0);
        int h = ROW_H - 6, ty = ry + (h - t48_font_normal.height) / 2;
        t48_ui_ink ink;
        t48_ui_row(s, LIST_X, ry, w, h, i == sel, &ink);
        if (i == nwads) {
            t48_text(s, LIST_X + 18, ty, &t48_font_bold, ink.text, "Controls");
            t48_text_right(s, LIST_X + w - 18, ty, &t48_font_normal, ink.dim, "Keys and what they do");
        } else {
            t48_text_fit(s, LIST_X + 18, ty, w - 250, &t48_font_bold, ink.text, wads[i].name);
            t48_text_right(s, LIST_X + w - 18, ty, &t48_font_normal, ink.dim, wads[i].note);
        }
    }

    if (notice[0]) {
        t48_ui_notice(s, LIST_X, s->h - 76, notice, notice_bad ? T48_UI_STOP : T48_UI_PLAIN);
    } else {
        const char *hint = t48_has_touch() ? "Touch a game to play.   X closes."
                                           : "Arrows choose.   OK: play.   X: close.";
        t48_text_centre(s, s->w / 2, s->h - 56, &t48_font_small, TH->dim, hint);
        t48_text_centre(s, s->w / 2, s->h - 36, &t48_font_small, TH->dim,
                        "WADs go in the data folder or on a USB stick.");
    }
    t48_damage_all();
}

/* ---------- the controls ---------- */

static const char *const control_rows[][2] = {
    {"Arrows", "Move forward and back, turn"},
    {"OK", "Fire; choose in a menu; again for yes"},
    {"*", "Use: open doors, press switches"},
    {"0", "Strafe, held with left and right"},
    {"1 to 7", "Weapons"},
    {"8", "Run, held"},
    {"#", "Map"},
    {"X", "Menu; a question is answered no"},
    {"Hold X", "Home; the game waits"},
    {"Volume", "Loudness"},
};

static void draw_controls(void)
{
    int y = t48_ui_head_h() + 22;

    t48_ui_clear(s, TH->bg);
    t48_ui_header(s, "Controls", 1, 0);
    for (size_t i = 0; i < sizeof control_rows / sizeof *control_rows; i++, y += 31) {
        t48_text(s, 40, y, &t48_font_bold, TH->text, control_rows[i][0]);
        t48_text(s, 210, y, &t48_font_normal, TH->dim, control_rows[i][1]);
    }
    t48_text_centre(s, s->w / 2, s->h - 56, &t48_font_small, TH->faint,
                    "Freedoom comes with the app. Doom's menu saves games in the data folder.");
    t48_damage_all();
}

/* ---------- starting a game ---------- */

static void busy_draw(void)
{
    int barw = 560;
    t48_ui_clear(s, TH->bg);
    t48_ui_header(s, "Doom", 0, 0);
    t48_text_centre(s, s->w / 2, 150, &t48_font_head, TH->text, busy_what);
    t48_text_centre(s, s->w / 2, 205, &t48_font_normal, TH->dim, busy_note);
    if (busy_keep) {
        t48_fill(s, (s->w - barw) / 2, 260, barw, 16, TH->line);
        if (busy_permille > 0)
            t48_fill(s, (s->w - barw) / 2, 260, barw * busy_permille / 1000, 16, TH->accent);
        t48_text_centre(s, s->w / 2, 300, &t48_font_small, TH->faint,
                        "It is not kept: a reboot clears it, and it is made again when played.");
    }
    t48_damage_all();
}

static void progress(int permille, void *ctx)
{
    t48_event ev;
    (void)ctx;
    if (permille < busy_permille + 15 && permille < 1000) return;
    busy_permille = permille;
    busy_draw();
    while (t48_poll(&ev, 0) > 0)
        if (ev.type == T48_EV_QUIT) exit(0);
}

static void start_wad(const doom_wad *w)
{
    char path[400], err[96] = "";
    long long started = t48_now_us();

    write_last(w->path);
    notice[0] = 0;
    mode = M_BUSY;
    busy_what = w->name;
    busy_permille = 0;
    busy_keep = w->packed;
    busy_note = w->packed ? "Freedoom is packed with the app and is unpacked once into memory."
                          : "Loading the WAD.";
    busy_draw();
    if (wad_open(w, path, sizeof path, w->packed ? progress : NULL, NULL, err, sizeof err) < 0) {
        mode = M_LIST;
        snprintf(notice, sizeof notice, "%s", err);
        notice_bad = 1;
        draw_list();
        return;
    }
    if (w->packed) printf("doom: Freedoom ready in %.1f s\n", (t48_now_us() - started) / 1e6);
    busy_what = w->name;
    busy_note = "Starting Doom";
    busy_keep = 0;
    busy_draw();
    game_run(path);
    /* Doom quits with exit(); if it comes back, leave quietly */
    exit(0);
}

/* ---------- keys and touches ---------- */

static void choose(void)
{
    if (sel == nwads) {
        mode = M_CONTROLS;
        draw_controls();
        return;
    }
    if (sel >= 0 && sel < nwads) start_wad(&wads[sel]);
}

static void on_key(int key, int down)
{
    if (!down) return;
    if (mode == M_CONTROLS) {
        if (key == T48_KEY_BACK || key == T48_KEY_OK) {
            mode = M_LIST;
            draw_list();
        }
        return;
    }
    if (mode != M_LIST) return;
    switch (key) {
    case T48_KEY_UP:
        sel = (sel + nwads) % (nwads + 1);
        draw_list();
        break;
    case T48_KEY_DOWN:
        sel = (sel + 1) % (nwads + 1);
        draw_list();
        break;
    case T48_KEY_OK:
        choose();
        break;
    case T48_KEY_BACK:
        exit(0);
    }
}

static void on_touch(int state, int x, int y)
{
    int rows = nwads + 1;
    int list_y = LIST_Y + (nwads ? 0 : 20);

    if (state != T48_TOUCH_DOWN) return;
    if (mode == M_CONTROLS) {
        if (x < 130 && y < t48_ui_head_h()) {
            mode = M_LIST;
            draw_list();
        }
        return;
    }
    if (mode != M_LIST || y < t48_ui_head_h()) return;
    for (int i = top; i < rows && i < top + VISIBLE; i++) {
        int ry = list_y + (i - top) * ROW_H + (i == nwads && nwads ? 14 : 0);
        if (y >= ry && y < ry + ROW_H - 6) {
            sel = i;
            draw_list();
            choose();
            return;
        }
    }
}

int main(void)
{
    t48_event ev;
    char was[320];

    setvbuf(stdout, NULL, _IONBF, 0);
    if (t48_app_init() < 0) return 1;
    s = t48_screen();
    read_last(was, sizeof was);
    rescan();
    sel = nwads ? 0 : nwads;
    for (int i = 0; i < nwads; i++)
        if (!strcmp(wads[i].path, was)) sel = i;
    notice[0] = 0;
    t48_timer(0, 2000, 1);
    draw_list();

    for (;;) {
        if (t48_poll(&ev, -1) < 0) break;
        switch (ev.type) {
        case T48_EV_KEY: on_key(ev.key, ev.state); break;
        case T48_EV_TOUCH: on_touch(ev.state, ev.x, ev.y); break;
        case T48_EV_TIMER:
            if (mode == M_LIST && rescan()) draw_list();
            break;
        case T48_EV_RESUME:
        case T48_EV_THEME:
            if (mode == M_LIST) draw_list();
            else if (mode == M_CONTROLS) draw_controls();
            break;
        case T48_EV_QUIT:
            return 0;
        }
    }
    return 0;
}
