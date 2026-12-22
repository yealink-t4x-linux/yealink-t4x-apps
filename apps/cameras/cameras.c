// SPDX-License-Identifier: AGPL-3.0-or-later
/* cameras: up to eight network cameras, four of them in the tiles. In the
 * tiles each is shown by fetching its JPEG picture again and again (a
 * snapshot address); one on the whole screen plays its H.264 stream instead
 * if it has an rtsp:// address, and falls back to pictures if the stream
 * fails. Left and right on the whole screen go through every camera, those
 * kept out of the tiles too. Each camera has a thread that fetches (fetch.c)
 * or receives (rtsp.c), decodes (picture.c, vdec.c) and fits the picture to
 * its box; this thread only copies finished pictures to the screen.
 *
 * The cameras are set on CCTV's page on the web setup page (web/), which
 * writes cameras.json: an address and a login each, and CCTV finds the rest
 * (discover.c, into found.json). Both files are read again when either
 * changes, with the app open. */
#include <errno.h>
#include <fcntl.h>
#include <sys/inotify.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "camcfg.h"
#include "discover.h"
#include "fetch.h"
#include "picture.h"
#include "rtsp.h"
#include "vdec.h"
#include "t48.h"

#define MAXCAM CAM_MAX
#define WATCH_FILES 7          /* the id t48_watch_fd gives the folder's inotify */
#define GAP 2
#define INTERVAL_MIN 100
#define INFO_MS 5000
#define TIMER_INFO 1
#define TIMER_ALERT 2             /* opened by an alert, and left alone: closes after alert_stay */
#define STREAM_RETRY_MS 20000   /* the longest wait before trying a failed stream again */

enum { WAITING, SHOWING, FAILING };
enum { GRID, FULL };

struct cam {
    char name[64], url[700], rtsp_url[700];   /* the addresses with the login in them */
    char why[96];              /* with neither address: why not (being looked for, or what failed) */
    int num;                   /* its place in cameras.json, 1 to 8: an alert's action names it */
    int quit;                  /* under mu: its thread is to end (the cameras have changed) */
    fetcher *f;
    picture *pic;
    rtsp *rt;                  /* with an rtsp:// address */
    vdec *vd;
    uint32_t *hold;            /* its last tile picture, shown bigger until the whole screen has one */
    int hold_w, hold_h, hold_ok;
    pthread_t th;
    /* under mu */
    int want, bw, bh, gen;     /* this thread to it: fetch, for a box this size */
    int every;                 /* and this often, in ms */
    int stream;                /* play the stream rather than fetch pictures */
    int streaming;             /* its thread to this: stream pictures are coming */
    char smsg[64];             /* why the stream is not playing */
    uint32_t *front, *back;    /* the picture last made, and the one being made */
    int fgen, fresh;
    int state;
    char msg[64];
    int jw, jh, jscale;
    long long times[8];        /* when the last pictures came, for the rate */
    int ntimes, shown;         /* shown: there is a picture for this box */
};

static struct cam cams[MAXCAM];
static int tile[CAM_TILES], ntile;   /* the cameras in the tiles, in order */
static char cams_sig[8192];          /* what the cameras were made from, to see whether a change matters */
static int ncam, interval_ms = 1000, interval_tiles = 1000, crop, deblock = 1;   /* intervals: one camera, the tiles */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv;
static int wake[2] = {-1, -1};

static t48_surface *s;
static int small, touch;
static int view = GRID, cur, ring, info, paused;
/* Each screen is drawn whole, off the screen, and shown in one go (flipped), so
 * the menu over a picture never flashes off between the picture and the menu
 * being drawn. A shell too old to flip gets damage as before. */
static int flipping;
static char alert_line[96];     /* opened by an alert (level 12): what it was, shown over the camera */
static int alert_stay = 60;     /* seconds; 0: stays */
static int full_shown;          /* pictures shown on the whole screen since full_since, for the log */
static long long full_since;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---------- each camera's thread ---------- */

static int has_key(const uint8_t *au, size_t len)
{
    for (size_t i = 0; i + 4 < len; i++)
        if (!au[i] && !au[i + 1] && au[i + 2] == 1 && (au[i + 3] & 0x1F) == 5) return 1;
    return 0;
}

static int keep_streaming(struct cam *c, int gen)
{
    pthread_mutex_lock(&mu);
    int go = c->want && c->stream && c->gen == gen;
    pthread_mutex_unlock(&mu);
    return go;
}

/* play the stream into the box until told to stop (0) or it fails (-1, why in err) */
static int run_stream(struct cam *c, int gen, int bw, int bh, char *err, size_t errn)
{
    static const uint8_t none[64];
    if (rtsp_start(c->rt, err, errn) < 0) return keep_streaming(c, gen) ? -1 : 0;
    vdec_reset(c->vd);
    size_t pl;
    const uint8_t *pp = rtsp_params(c->rt, &pl);
    if (pl) {
        uint8_t pb[512 + 64];
        memcpy(pb, pp, pl);
        memcpy(pb + pl, none, 64);
        int w, h;
        vdec_picture(c->vd, pb, pl, c->back, bw, bh, crop, &w, &h, err, errn);
    }
    int seen_key = 0, logged = 0;
    while (keep_streaming(c, gen)) {
        const uint8_t *au;
        size_t len;
        if (rtsp_next(c->rt, &au, &len, err, errn) < 0) break;
        if (!seen_key && !has_key(au, len)) continue;   /* a picture needs the key picture before it */
        seen_key = 1;
        int w, h, got = vdec_picture(c->vd, au, len, c->back, bw, bh, crop, &w, &h, err, errn);
        if (got < 0) break;
        if (!got) continue;
        pthread_mutex_lock(&mu);
        if (gen == c->gen) {
            uint32_t *t = c->front;
            c->front = c->back;
            c->back = t;
            c->fgen = gen;
            c->state = SHOWING;
            c->jw = w, c->jh = h, c->jscale = 0;
            c->times[c->ntimes++ % 8] = now_ms();
            c->shown = 1;
            c->streaming = 1;
            c->smsg[0] = 0;
            c->fresh = 1;
        }
        pthread_mutex_unlock(&mu);
        if (!logged) { fprintf(stderr, "cameras: %s: stream, %d x %d (%s)\n", c->name, w, h, rtsp_where(c->rt)); logged = 1; }
        if (write(wake[1], "", 1) < 0 && errno != EAGAIN) break;
    }
    int stopped = !keep_streaming(c, gen);
    rtsp_stop(c->rt);
    pthread_mutex_lock(&mu);
    c->streaming = 0;
    pthread_mutex_unlock(&mu);
    return stopped ? 0 : -1;
}

static void *worker(void *arg)
{
    struct cam *c = arg;
    char err[64];
    int fails = 0, last_state = -1;
    long long stream_retry = 0;
    int stream_fails = 0, snap_gen = -1;
    for (;;) {
        pthread_mutex_lock(&mu);
        while (!c->want && !c->quit) {
            pthread_mutex_unlock(&mu);
            fetch_close(c->f);   /* off the screen: no connection left open */
            pthread_mutex_lock(&mu);
            if (!c->want && !c->quit) pthread_cond_wait(&cv, &mu);
        }
        if (c->quit) { pthread_mutex_unlock(&mu); fetch_close(c->f); return NULL; }
        int gen = c->gen, bw = c->bw, bh = c->bh, every = c->every, stream = c->stream;
        if (!stream) stream_retry = 0, stream_fails = 0;   /* a fresh try the next time it is opened */
        pthread_mutex_unlock(&mu);

        /* a stream takes a while to its first key picture (seconds, on some cameras): one
         * picture from the picture URL first, where there is one and nothing is showing yet */
        pthread_mutex_lock(&mu);
        int snap = stream && c->url[0] && snap_gen != gen && !c->shown;
        pthread_mutex_unlock(&mu);
        if (stream && c->url[0]) snap_gen = gen;
        if (stream && !snap && now_ms() >= stream_retry) {
            int r = run_stream(c, gen, bw, bh, err, sizeof err);
            if (r == 0) { stream_fails = 0; continue; }   /* told to stop: see what is wanted now */
            fprintf(stderr, "cameras: %s: %s (%s)\n", c->name, err, rtsp_where(c->rt));
            /* again after 2 s, then 4, 8, 16 and 20 */
            long long wait = 2000LL << (stream_fails < 4 ? stream_fails : 4);
            stream_fails++;
            stream_retry = now_ms() + (wait < STREAM_RETRY_MS ? wait : STREAM_RETRY_MS);
            pthread_mutex_lock(&mu);
            snprintf(c->smsg, sizeof c->smsg, "%s", err);
            c->fresh = 1;
            pthread_mutex_unlock(&mu);
            if (write(wake[1], "", 1) < 0 && errno != EAGAIN) break;
        }
        if (!c->url[0]) {   /* a stream only: nothing to fetch, so wait to be told otherwise */
            pthread_mutex_lock(&mu);
            if (!stream) {
                c->state = WAITING;
                snprintf(c->msg, sizeof c->msg, "%s", c->rt ? "Stream only: open it" : c->why);
                c->fresh = 1;
                if (write(wake[1], "", 1) < 0 && errno != EAGAIN) {}   /* shown now, not after the wait */
            }
            long long left = stream ? stream_retry - now_ms() : 0;
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_sec += left > 0 ? left / 1000 + 1 : 3600;
            while (c->want && c->gen == gen && c->stream == stream && (!stream || now_ms() < stream_retry))
                if (pthread_cond_timedwait(&cv, &mu, &ts)) break;
            pthread_mutex_unlock(&mu);
            if (write(wake[1], "", 1) < 0 && errno != EAGAIN) break;
            continue;
        }

        long long t0 = now_ms();
        unsigned char *jpg;
        size_t len;
        int jw = 0, jh = 0, sc = 0;
        int r = fetch_get(c->f, &jpg, &len, err, sizeof err);
        if (r == 0) r = picture_make(c->pic, jpg, len, c->back, bw, bh, crop, &jw, &jh, &sc, err, sizeof err);

        pthread_mutex_lock(&mu);
        if (r == 0) {
            if (gen == c->gen) {
                uint32_t *t = c->front;
                c->front = c->back;
                c->back = t;
                c->fgen = gen;
                c->streaming = 0;
                c->state = SHOWING;
                c->jw = jw, c->jh = jh, c->jscale = sc;
                c->times[c->ntimes++ % 8] = now_ms();
                c->shown = 1;
                c->fresh = 1;
            }
            fails = 0;
        } else if (c->want) {   /* not a fetch cut short by going off the screen */
            c->state = FAILING;
            snprintf(c->msg, sizeof c->msg, "%s", err);
            c->fresh = 1;
            fails++;
        }
        int st = c->state;
        pthread_mutex_unlock(&mu);
        if (st != last_state || (st == FAILING && fails == 1)) {
            if (st == FAILING) fprintf(stderr, "cameras: %s: %s (%s)\n", c->name, err, fetch_where(c->f));
            else if (st == SHOWING) fprintf(stderr, "cameras: %s: %d x %d pictures (%s)\n", c->name, jw, jh, fetch_where(c->f));
            last_state = st;
        }
        if (write(wake[1], "", 1) < 0 && errno != EAGAIN) break;
        if (snap) continue;   /* now the stream */

        /* until the next is due: the interval, or longer while it fails */
        long long delay = every;
        if (fails) {
            delay = 2000LL << (fails > 4 ? 4 : fails - 1);
            if (delay > 20000) delay = 20000;
        }
        long long due = t0 + delay;
        pthread_mutex_lock(&mu);
        while (c->want && c->gen == gen && c->stream == stream && (!stream || now_ms() < stream_retry || due < stream_retry)) {
            long long left = due - now_ms();
            if (left <= 0) break;
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_sec += left / 1000;
            ts.tv_nsec += (left % 1000) * 1000000;
            if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&cv, &mu, &ts);
        }
        pthread_mutex_unlock(&mu);
    }
    return NULL;
}

/* ---------- where things go ---------- */

static int cols(void) { return ntile > 1 ? 2 : 1; }
static int rows(void) { return ntile > 2 ? 2 : 1; }
/* the tiles are there to go back to: two cameras or more in them */
static int has_grid(void) { return ntile > 1; }

/* camera i's place in the tiles, or -1 */
static int slot_of(int i)
{
    for (int k = 0; k < ntile; k++)
        if (tile[k] == i) return k;
    return -1;
}

/* the box tile k fills */
static void slot_box(int k, int *x, int *y, int *w, int *h)
{
    int c = cols(), r = rows();
    int tw = (s->w - GAP * (c - 1)) / c, th = (s->h - GAP * (r - 1)) / r;
    *x = (k % c) * (tw + GAP);
    *y = (k / c) * (th + GAP);
    *w = tw;
    *h = th;
}

/* the box camera i fills now; one not in the tiles keeps the size it had */
static void box(int i, int *x, int *y, int *w, int *h)
{
    if (view == FULL) { *x = 0, *y = 0, *w = s->w, *h = s->h; return; }
    int k = slot_of(i);
    if (k < 0) { *x = 0, *y = 0, *w = cams[i].bw ? cams[i].bw : s->w, *h = cams[i].bh ? cams[i].bh : s->h; return; }
    slot_box(k, x, y, w, h);
}

/* in the tiles, cur is a tile; on the whole screen, a camera */
static int visible(int i) { return view == GRID ? slot_of(i) >= 0 : i == cur; }

/* tell the threads what is on the screen now */
static void arrange(int running)
{
    int stopped[MAXCAM] = {0};
    pthread_mutex_lock(&mu);
    for (int i = 0; i < ncam; i++) {
        struct cam *c = &cams[i];
        int x, y, w, h;
        box(i, &x, &y, &w, &h);
        int want = running && visible(i);
        if (want && !c->front) {   /* its pictures' room, made when it is first on the screen */
            size_t px = (size_t)s->w * s->h;
            c->front = malloc(px * 4);
            c->back = malloc(px * 4);
            c->hold = malloc(px * 4);
            if (!c->front || !c->back || !c->hold) {
                free(c->front), free(c->back), free(c->hold);
                c->front = c->back = c->hold = NULL;
                want = 0;
            }
        }
        if (w != c->bw || h != c->bh || want != c->want) {
            if (w != c->bw || h != c->bh) { c->gen++; c->shown = 0; }
            c->ntimes = 0;   /* the rate from now: not counting the time it was off the screen */
            c->bw = w, c->bh = h;
            c->want = want;
        }
        c->every = view == FULL ? interval_ms : interval_tiles;
        int stream = want && view == FULL && c->rt;
        stopped[i] = c->stream && !stream;
        c->stream = stream;
    }
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < ncam; i++) {
        if (!running) fetch_abort(cams[i].f);
        if (stopped[i]) rtsp_abort(cams[i].rt);   /* wake it from waiting on the stream */
    }
}

/* ---------- drawing ---------- */

static void damage(int x, int y, int w, int h)
{
    if (!flipping) t48_damage(x, y, w, h);   /* a damage would take the screen back from flipping */
}


static const uint32_t INK = T48_RGB(244, 243, 238), DIM = T48_RGB(163, 162, 153);

static uint32_t lamp_colour(int state)
{
    const t48_theme *th = t48_theme_now();
    return state == SHOWING ? th->good : state == FAILING ? th->bad : th->accent;
}

static void wrap(int x, int y, int maxw, const t48_font *f, uint32_t colour, const char *text)
{
    char line[256] = "", word[128];
    for (const char *p = text; *p;) {
        size_t n = strcspn(p, " ");
        snprintf(word, sizeof word, "%.*s", (int)n, p);
        p += n;
        while (*p == ' ') p++;
        char next[400];
        snprintf(next, sizeof next, "%s%s%s", line, line[0] ? " " : "", word);
        if (line[0] && t48_text_width(f, next) > maxw) {
            t48_text(s, x, y, f, colour, line);
            y += f->height + 4;
            snprintf(line, sizeof line, "%s", word);
        } else snprintf(line, sizeof line, "%s", next);
    }
    if (line[0]) t48_text(s, x, y, f, colour, line);
}

static void draw_none(void)
{
    const t48_theme *th = t48_theme_now();
    t48_ui_clear(s, th->bg);
    t48_ui_header(s, "CCTV", touch, 0);
    int m = small ? 12 : 24, y = t48_ui_head_h() + (small ? 12 : 24);
    t48_text(s, m, y, &t48_font_bold, th->text, "No cameras set");
    y += t48_font_bold.height + (small ? 8 : 14);
    wrap(m, y, s->w - 2 * m, &t48_font_normal, th->dim,
         "Add up to eight cameras on the phone's web setup page: Apps, CCTV, Cameras. Give each its address and login, "
         "and CCTV finds the rest.");
    if (t48_has_softkeys()) {
        static const char *const label[4] = {NULL, NULL, NULL, "Close"};
        t48_ui_softkeys(s, label, NULL);
    }
    damage(0, 0, s->w, s->h);
}

/* camera i's picture, or why there is none, in its box; its name over it in the tiles */
static void draw_cam(int i)
{
    struct cam *c = &cams[i];
    int x, y, w, h;
    box(i, &x, &y, &w, &h);
    const t48_font *f = small ? &t48_font_small : &t48_font_bold;
    pthread_mutex_lock(&mu);
    int have = c->shown && c->fgen == c->gen;
    int state = c->state;
    char msg[64];
    snprintf(msg, sizeof msg, "%s", c->msg);
    if (have) t48_blit(s, x, y, c->front, w, h, w);
    pthread_mutex_unlock(&mu);
    int held = !have && view == FULL && c->hold_ok;
    if (held) {   /* its tile's picture, bigger, until the first on the whole screen */
        for (int yy = 0; yy < h; yy++) {
            const uint32_t *src = c->hold + (size_t)(yy * c->hold_h / h) * c->hold_w;
            uint32_t *d = s->px + (size_t)(y + yy) * s->stride + x;
            for (int xx = 0; xx < w; xx++) d[xx] = src[xx * c->hold_w / w];
        }
    } else if (!have) {
        t48_fill(s, x, y, w, h, T48_RGB(0, 0, 0));
        int cy = y + h / 2 - t48_font_normal.height;
        if (state == WAITING && msg[0]) t48_text_centre(s, x + w / 2, cy, &t48_font_normal, DIM, msg);
        else if (state == FAILING) {
            t48_text_centre(s, x + w / 2, cy, &t48_font_bold, lamp_colour(FAILING), msg);
            t48_text_centre(s, x + w / 2, cy + t48_font_bold.height + 6, f == &t48_font_small ? f : &t48_font_normal, DIM, "Trying again");
        } else t48_text_centre(s, x + w / 2, cy, &t48_font_normal, DIM, "Waiting for a picture");
    }
    if (view == GRID) {
        char cap[140];
        if (state == FAILING && have) snprintf(cap, sizeof cap, "%s: %s", c->name, msg);
        else snprintf(cap, sizeof cap, "%s", c->name);
        int pad = small ? 5 : 8, lh = f->height + pad, lw = t48_text_width(f, cap) + lh + pad;
        if (lw > w) lw = w;
        t48_fill_alpha(s, x, y + h - lh, lw, lh, T48_RGB(0, 0, 0), 170);
        int ls = f->height / 2;
        t48_fill(s, x + pad, y + h - lh + (lh - ls) / 2, ls, ls, lamp_colour(state));
        t48_text_fit(s, x + pad + ls + pad, y + h - lh + pad / 2, lw - ls - 3 * pad, f, INK, cap);
        if (ring && slot_of(i) == cur) {
            for (int k = 0; k < 3; k++) t48_rect(s, x + k, y + k, w - 2 * k, h - 2 * k, INK);
        }
    }
    damage(x, y, w, h);
}

static void draw_empty(int k)
{
    int x, y, w, h;
    slot_box(k, &x, &y, &w, &h);
    t48_fill(s, x, y, w, h, t48_theme_now()->panel);
    damage(x, y, w, h);
}

static int btn_y(void) { return s->h - 16 - 56; }

/* over the one camera: its name, how it is doing, and on a touch screen a way about */
static void draw_info(void)
{
    struct cam *c = &cams[cur];
    int hh = t48_ui_head_h(), m = small ? 10 : 24;
    char line[160], where[24];
    t48_fill_alpha(s, 0, 0, s->w, hh, T48_RGB(0, 0, 0), 205);
    int x = m;
    if (touch) {
        t48_ui_chevron(s, x + 5, hh / 2, 8, -1, 3, INK);
        x += 26;
    }
    const t48_font *nf = small ? &t48_font_bold : &t48_font_head;
    x = t48_text(s, x, (hh - nf->height) / 2, nf, INK, c->name) + (small ? 10 : 16);
    pthread_mutex_lock(&mu);
    int state = c->state;
    if (alert_line[0]) {
        snprintf(line, sizeof line, "%s", alert_line);
    } else if (c->streaming && c->shown) {
        if (small) snprintf(line, sizeof line, "Stream");
        else snprintf(line, sizeof line, "Stream, %d x %d%s", c->jw, c->jh, deblock ? "" : ", no deblocking");
    } else if (c->stream && !c->smsg[0]) snprintf(line, sizeof line, "Opening the stream");
    else if (c->stream && (!c->url[0] || state == FAILING)) snprintf(line, sizeof line, "%s", c->smsg);
    else if (state == FAILING) snprintf(line, sizeof line, "%s", c->msg);
    else if (!c->url[0] && !c->rt) snprintf(line, sizeof line, "%s", c->why);
    else if (!c->shown) snprintf(line, sizeof line, "Waiting for a picture");
    else if (c->stream && small) snprintf(line, sizeof line, "%s", c->smsg);
    else if (c->stream) snprintf(line, sizeof line, "%s; pictures every %d ms", c->smsg, interval_ms);
    else {
        static const char *const part[4] = {"", ", read at 1/2", ", read at 1/4", ", read at 1/8"};
        if (small) snprintf(line, sizeof line, "Every %d ms", interval_ms);
        else snprintf(line, sizeof line, "Every %d ms, %d x %d%s", interval_ms, c->jw, c->jh, part[c->jscale & 3]);
    }
    pthread_mutex_unlock(&mu);
    where[0] = 0;
    if (ncam > 1) snprintf(where, sizeof where, "%d of %d", cur + 1, ncam);
    int rw = where[0] ? t48_text_width(&t48_font_normal, where) + m : 0;
    const t48_font *sf = small ? &t48_font_small : &t48_font_normal;
    int ls = sf->height / 2;
    t48_fill(s, x, (hh - ls) / 2, ls, ls, lamp_colour(state));
    int bad = state == FAILING || (c->stream && c->smsg[0]);
    t48_text_fit(s, x + ls + 8, (hh - sf->height) / 2, s->w - x - ls - 8 - rw - m, sf, bad ? lamp_colour(FAILING) : DIM, line);
    if (rw) t48_text_right(s, s->w - m, (hh - t48_font_normal.height) / 2, &t48_font_normal, DIM, where);
    damage(0, 0, s->w, hh);
    if (touch && ncam > 1) {
        int bw = (s->w - 32 - 20) / 3, by = btn_y();
        t48_ui_btn(s, 16, by, bw, 56, "Previous", T48_UI_PLAIN);
        t48_ui_btn(s, 16 + bw + 10, by, bw, 56, has_grid() ? "Tiles" : "Close", T48_UI_PLAIN);
        t48_ui_btn(s, 16 + 2 * (bw + 10), by, bw, 56, "Next", T48_UI_PLAIN);
        damage(0, by, s->w, 56);
    }
}

/* the whole screen, then shown */
static void draw_all(void)
{
    if (paused) return;
    if (!ncam) draw_none();
    else if (view == FULL) {   /* the picture's box is the whole screen */
        draw_cam(cur);
        if (info) draw_info();
    } else {
        t48_fill(s, 0, 0, s->w, s->h, T48_RGB(0, 0, 0));
        damage(0, 0, s->w, s->h);
        for (int k = 0; k < cols() * rows(); k++) {
            if (k < ntile) draw_cam(tile[k]);
            else draw_empty(k);
        }
    }
    if (flipping) s = t48_flip();   /* the next buffer holds an older screen: everything is drawn each time */
}

/* ---------- what the owner does ---------- */

/* how one camera did on the whole screen, for the log when it leaves it */
static void full_report(void)
{
    if (view != FULL || !ncam) return;
    long long t = now_ms() - full_since;
    if (t > 2000 && full_shown > 1)
        fprintf(stderr, "cameras: %s: %d pictures in %.1f s on the whole screen, %.1f a second\n", cams[cur].name, full_shown,
                t / 1000.0, full_shown * 1000.0 / t);
    full_shown = 0;
    full_since = now_ms();
}

static void show_info(int on)
{
    info = on;
    t48_timer(TIMER_INFO, on ? INFO_MS : 0, 0);
}

/* every camera's tile picture, to show bigger until each has one for the whole screen */
static void hold_tiles(void)
{
    pthread_mutex_lock(&mu);
    for (int k = 0; k < ncam; k++) {
        struct cam *c = &cams[k];
        c->hold_ok = c->shown && c->fgen == c->gen && c->hold && slot_of(k) >= 0;
        if (c->hold_ok) {
            memcpy(c->hold, c->front, (size_t)c->bw * c->bh * 4);
            c->hold_w = c->bw, c->hold_h = c->bh;
        }
    }
    pthread_mutex_unlock(&mu);
}

static void go_full(int i)
{
    hold_tiles();
    full_shown = 0;
    full_since = now_ms();
    view = FULL;
    cur = i;
    show_info(1);
    arrange(1);
    draw_all();
}

static void go_grid(void)
{
    full_report();
    int k = slot_of(cur);
    cur = k >= 0 ? k : 0;
    view = GRID;
    show_info(0);
    arrange(1);
    draw_all();
}

static void step(int d)
{
    full_report();
    cur = (cur + d + ncam) % ncam;
    show_info(1);
    arrange(1);
    draw_all();
}

/* 1: leave the app */
static int on_key(int key)
{
    if (!ncam) return key == T48_KEY_BACK || key == T48_KEY_SOFT4;
    if (key == T48_KEY_BACK) {
        if (view == FULL && has_grid()) { go_grid(); return 0; }
        return 1;
    }
    if (view == GRID) {
        int c = cols(), n = cols() * rows(), was = cur;
        if (key == T48_KEY_LEFT && cur % c) cur--;
        else if (key == T48_KEY_RIGHT && cur % c < c - 1 && cur + 1 < ntile) cur++;
        else if (key == T48_KEY_UP && cur >= c) cur -= c;
        else if (key == T48_KEY_DOWN && cur + c < n && cur + c < ntile) cur += c;
        else if (key == T48_KEY_OK) { go_full(tile[cur]); return 0; }
        if (!ring || was != cur) {
            ring = 1;
            draw_all();
        }
        return 0;
    }
    if (key == T48_KEY_LEFT && ncam > 1) step(-1);
    else if (key == T48_KEY_RIGHT && ncam > 1) step(1);
    else if (key == T48_KEY_OK) {
        show_info(!info);
        draw_all();
    }
    return 0;
}

static int on_tap(int x, int y)
{
    if (!ncam) return y < t48_ui_head_h() && x < 130;
    if (view == GRID) {
        for (int k = 0; k < ntile; k++) {
            int bx, by, bw, bh;
            slot_box(k, &bx, &by, &bw, &bh);
            if (x >= bx && x < bx + bw && y >= by && y < by + bh) { go_full(tile[k]); break; }
        }
        return 0;
    }
    if (!info) { show_info(1); draw_all(); return 0; }
    if (y < t48_ui_head_h() && x < 130) return on_key(T48_KEY_BACK);
    if (ncam > 1 && y >= btn_y() && y < btn_y() + 56) {
        int bw = (s->w - 32 - 20) / 3, k = (x - 16) / (bw + 10);
        if (k == 0) step(-1);
        else if (k == 1) { if (!has_grid()) return 1; go_grid(); }
        else step(1);
        return 0;
    }
    show_info(0);
    draw_all();
    return 0;
}

/* One of the agent's notifications was opened: "cam=N KIND". That camera, on the whole
 * screen, with what it saw over it; left alone, the app closes after alert_stay. */
static void opened(const char *action)
{
    static const char *const kinds[][2] = {{"visitor", "Someone at the door"}, {"people", "A person"}, {"vehicle", "A vehicle"},
                                           {"animal", "An animal"}, {"face", "A face"}, {"package", "A parcel"}, {"motion", "Movement"}};
    int num = 0;
    char kind[24] = "";
    if (sscanf(action, "cam=%d %23s", &num, kind) < 1) return;
    int i = 0;
    while (i < ncam && cams[i].num != num) i++;
    if (i == ncam) return;
    const char *what = kind;
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++)
        if (!strcmp(kinds[k][0], kind)) what = kinds[k][1];
    time_t t = time(NULL);
    struct tm tm;
    char hm[8];
    localtime_r(&t, &tm);
    strftime(hm, sizeof hm, "%H:%M", &tm);
    snprintf(alert_line, sizeof alert_line, "%s%s%s", *what ? what : "Alert", ", ", hm);
    fprintf(stderr, "cameras: opened for %s: %s\n", cams[i].name, alert_line);
    if (view == FULL && cur == i) { show_info(1); draw_all(); }
    else go_full(i);
    t48_timer(TIMER_INFO, 0, 0);   /* the alert stays up */
    info = 1;
    t48_timer(TIMER_ALERT, alert_stay * 1000, 0);
    draw_all();
}

/* the owner did something: an alert's screen is theirs now */
static void alert_over(void)
{
    if (!alert_line[0]) return;
    alert_line[0] = 0;
    t48_timer(TIMER_ALERT, 0, 0);
}

/* ---------- the cameras, from the files ---------- */

/* discovery, when the agent is not let run to do it: on a thread, as it takes seconds */
static pthread_t disc_th;
static volatile int disc_busy, disc_done, disc_stop;
static int looked_for;
static char disc_for[4096];     /* the addresses and logins it last looked for: each set is looked for once */

/* the cameras as this app uses them: if this is unchanged, a change to the files does not matter here */
static void cams_signature(const struct camcfg_all *all, char *out, size_t n)
{
    out[0] = 0;
    for (int i = 0; i < all->n; i++) {
        const struct camcfg *c = &all->cam[i];
        size_t l = strlen(out);
        snprintf(out + l, n - l, "%d|%s|%s|%s|%s|%s|%d|%d|%d|%s\n", c->num, c->shown_name, c->picture, c->stream, c->user, c->pass,
                 c->picture_query, c->tiles, c->found, c->error);
    }
}

static void *disc_main(void *arg)
{
    (void)arg;
    struct camcfg_all all;
    camcfg_load(NULL, &all);
    discover_run(NULL, &all, (long long)time(NULL) - all.scanned > 600, 1, &disc_stop);
    disc_done = 1;
    if (write(wake[1], "", 1) < 0) {}
    return NULL;
}

static void start_discovery(void)
{
    if (disc_busy) return;
    struct camcfg_all all;
    camcfg_load(NULL, &all);
    char f[sizeof disc_for] = "";
    for (int i = 0; i < all.n; i++) {
        size_t l = strlen(f);
        snprintf(f + l, sizeof f - l, "%s|%s|%s\n", all.cam[i].address, all.cam[i].user, all.cam[i].pass);
    }
    size_t l = strlen(f);
    snprintf(f + l, sizeof f - l, "scan %d", all.scan);
    if (!strcmp(f, disc_for)) return;   /* looked for already, since this app started */
    snprintf(disc_for, sizeof disc_for, "%s", f);
    disc_busy = 1;
    pthread_create(&disc_th, NULL, disc_main, NULL);
}

static int build_cams(const struct camcfg_all *all)
{
    ncam = ntile = 0;
    cams_signature(all, cams_sig, sizeof cams_sig);
    for (int i = 0; i < all->n && ncam < MAXCAM; i++) {
        const struct camcfg *cc = &all->cam[i];
        struct cam *c = &cams[ncam];
        memset(c, 0, sizeof *c);
        c->num = cc->num;
        snprintf(c->name, sizeof c->name, "%s", cc->shown_name);
        if (cc->picture[0]) camcfg_with_login(cc, cc->picture, cc->picture_query, c->url, sizeof c->url);
        if (cc->stream[0]) camcfg_with_login(cc, cc->stream, 0, c->rtsp_url, sizeof c->rtsp_url);
        if (!c->url[0] && !c->rtsp_url[0])
            snprintf(c->why, sizeof c->why, "%s", cc->found < 0 ? cc->error : cc->found == 0 && cc->address[0] ? "Looking for the camera" : "No picture or stream");
        if (cc->tiles && ntile < CAM_TILES) tile[ntile++] = ncam;
        c->f = fetch_new(c->url);
        c->pic = picture_new();
        if (!c->f || !c->pic) return -1;
        if (c->rtsp_url[0]) {
            c->rt = rtsp_new(c->rtsp_url);
            c->vd = vdec_new(deblock);
            if (!c->rt || !c->vd) return -1;
        }
        ncam++;
    }
    fprintf(stderr, "cameras: %d camera%s, %d in the tiles\n", ncam, ncam == 1 ? "" : "s", ntile);
    for (int i = 0; i < ncam; i++) pthread_create(&cams[i].th, NULL, worker, &cams[i]);
    return 0;
}

/* every camera's thread ended, and everything of theirs freed */
static void teardown(void)
{
    pthread_mutex_lock(&mu);
    for (int i = 0; i < ncam; i++) cams[i].quit = 1, cams[i].want = 0;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
    for (int i = 0; i < ncam; i++) {
        fetch_abort(cams[i].f);
        if (cams[i].rt) rtsp_abort(cams[i].rt);
    }
    for (int i = 0; i < ncam; i++) {
        struct cam *c = &cams[i];
        pthread_join(c->th, NULL);
        fetch_free(c->f);
        picture_free(c->pic);
        rtsp_free(c->rt);
        vdec_free(c->vd);
        free(c->front), free(c->back), free(c->hold);
    }
    memset(cams, 0, sizeof cams);
    ncam = ntile = 0;
}

/* cameras.json or found.json changed (the owner's page, discovery): the cameras again if it matters */
static void files_changed(void)
{
    struct camcfg_all all;
    camcfg_load(NULL, &all);
    char sig[sizeof cams_sig];
    cams_signature(&all, sig, sizeof sig);
    if (strcmp(sig, cams_sig)) {
        fprintf(stderr, "cameras: the cameras have changed\n");
        full_report();
        teardown();
        if (build_cams(&all) < 0) exit(1);
        alert_line[0] = 0;
        t48_timer(TIMER_ALERT, 0, 0);
        if (has_grid()) { view = GRID; cur = 0; show_info(0); }
        else { view = FULL; cur = ntile ? tile[0] : 0; show_info(ncam > 0); }
        arrange(!paused);
        draw_all();
    }
    if (discover_needed(&all, 0)) start_discovery();
}

int main(void)
{
    if (t48_app_init() < 0) return 1;
    s = t48_screen();
    t48_surface *fs = t48_flip_start();
    if (fs) { s = fs; flipping = 1; }
    small = t48_ui_is_small();
    touch = t48_has_touch();
    ring = !touch;   /* without touch the arrows are the way about: show where they are */

    interval_ms = atoi(t48_setting("interval", "1000"));
    if (interval_ms < INTERVAL_MIN) interval_ms = INTERVAL_MIN;
    interval_tiles = atoi(t48_setting("interval_tiles", "1000"));
    if (interval_tiles < INTERVAL_MIN) interval_tiles = INTERVAL_MIN;
    crop = !strcmp(t48_setting("fill", "false"), "true");
    deblock = strcmp(t48_setting("deblock", "true"), "false") != 0;
    alert_stay = atoi(t48_setting("alert_stay", "60"));

    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&cv, &ca);
    if (pipe2(wake, O_NONBLOCK | O_CLOEXEC) < 0) return 1;
    t48_watch_fd(wake[0], 0);
    /* cameras.json and found.json, written beside and renamed over */
    char dir[512];
    camcfg_path(NULL, "", dir, sizeof dir);
    dir[strlen(dir) - 1] = 0;
    int in = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (in >= 0 && inotify_add_watch(in, dir, IN_CLOSE_WRITE | IN_MOVED_TO) >= 0) t48_watch_fd(in, WATCH_FILES);
    discover_who = "cameras";
    struct camcfg_all all;
    camcfg_load(NULL, &all);
    if (build_cams(&all) < 0) return 1;
    looked_for = discover_needed(&all, 1);
    if (looked_for) start_discovery();
    if (ncam && !has_grid()) { view = FULL; cur = ntile ? tile[0] : 0; info = 1; t48_timer(TIMER_INFO, INFO_MS, 0); full_since = now_ms(); }
    /* started for an alert: OPENED is already waiting, right behind START. Taken before the
     * first picture, so the tiles never flash up first. */
    t48_event ev;
    char first[T48_NOTE_ACTION + 1] = "";
    while (t48_poll(&ev, 0) > 0) {
        if (ev.type == T48_EV_QUIT) return 0;
        if (ev.type == T48_EV_OPENED) snprintf(first, sizeof first, "%s", t48_opened_action());
    }
    if (first[0]) opened(first);
    else {
        arrange(1);
        draw_all();
    }

    while (t48_poll(&ev, -1) >= 0) {
        switch (ev.type) {
        case T48_EV_FD: {
            if (ev.id == WATCH_FILES) {
                char ib[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
                int ours = 0;
                ssize_t k;
                while ((k = read(in, ib, sizeof ib)) > 0)
                    for (char *p = ib; p < ib + k;) {
                        struct inotify_event *ie = (struct inotify_event *)p;
                        if (ie->len && (!strcmp(ie->name, "cameras.json") || !strcmp(ie->name, "found.json"))) ours = 1;
                        p += sizeof *ie + ie->len;
                    }
                if (ours) files_changed();
                break;
            }
            if (disc_done) {
                pthread_join(disc_th, NULL);
                disc_done = disc_busy = 0;
                files_changed();
            }
            char b[64];
            while (read(wake[0], b, sizeof b) > 0) {}
            int any = 0;
            for (int i = 0; i < ncam; i++) {
                pthread_mutex_lock(&mu);
                int fresh = cams[i].fresh;
                cams[i].fresh = 0;
                pthread_mutex_unlock(&mu);
                if (fresh && visible(i)) any = 1;
            }
            if (any && !paused) {
                draw_all();
                if (view == FULL) full_shown++;
            }
            break;
        }
        case T48_EV_TIMER:
            if (ev.id == TIMER_INFO && info) { info = 0; draw_all(); }
            if (ev.id == TIMER_ALERT && alert_line[0] && alert_stay > 0) {
                fprintf(stderr, "cameras: alert left alone for %d s: closing\n", alert_stay);
                full_report();
                return 0;
            }
            break;
        case T48_EV_OPENED:
            opened(t48_opened_action());
            break;
        case T48_EV_KEY:
            if (ev.state) alert_over();
            if (ev.state && on_key(ev.key)) { full_report(); return 0; }
            break;
        case T48_EV_TOUCH:
            if (ev.state == T48_TOUCH_DOWN) alert_over();
            if (ev.state == T48_TOUCH_UP && on_tap(ev.x, ev.y)) return 0;
            break;
        case T48_EV_PAUSE:
            arrange(0);   /* every connection closed */
            paused = 1;   /* no drawing until RESUME; the shell keeps the last picture */
            t48_paused();
            break;
        case T48_EV_RESUME:
            paused = 0;
            arrange(1);
            draw_all();
            break;
        case T48_EV_THEME:
            draw_all();
            break;
        case T48_EV_QUIT:
            return 0;
        }
    }
    return 0;
}
