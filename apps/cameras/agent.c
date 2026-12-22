// SPDX-License-Identifier: AGPL-3.0-or-later
/* cameras-agent: CCTV's agent (API level 12, the firmware's
 * docs/app-protocol.md#agents). The shell runs it in the background while the
 * owner lets it. It keeps found.json up to date (discover.c): the cameras on
 * the network, and what each camera in cameras.json has, looked for again
 * when the owner changes cameras.json on CCTV's page and every few minutes
 * for those that failed. And it watches each camera that has alerts set, over
 * ONVIF (onvif.c), turning what they see into notifications: the kinds the
 * owner marked urgent (the doorbell) open CCTV on that camera by itself; the
 * others are alerts, with a banner. Opening one opens CCTV on that camera
 * (OPENED's action, "cam=N KIND"). An alert can carry a still: the camera's
 * picture at that moment (alert_still). One thread a camera, which decides and
 * fetches; one for discovery; the main thread alone talks to the shell. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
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
#include "onvif.h"
#include "picture.h"
#include "t48.h"

#define MAXCAM CAM_MAX
#define RESCAN_MS (10 * 60 * 1000)   /* WS-Discovery again, and those that failed */
#define TIMER_RESCAN 1
#define PULL_S 20
#define RETRY_MAX_S 60
#define COOLDOWN_MS 30000       /* the same camera and kind alert at most this often */
#define TTL_S (6 * 3600)        /* listed this long unless seen */
#define STILL_W 240             /* the shell shows a notification's picture this big (NOTE_PIC_W x NOTE_PIC_H) */
#define STILL_H 135

struct watch {
    int num;                    /* the camera's place in cameras.json, 1 to 8 */
    int gen;
    char name[64];
    char kinds[128];            /* "Alert on": short names, comma separated; "all" for every kind */
    char urgent[128];           /* of those, the ones that open CCTV by themselves */
    char url[700];              /* its picture address with the login, for a still; "" for none */
    onvif_cam *oc;
    fetcher *f;
    picture *pic;
    uint32_t *still;
    pthread_t th;
    long long last[16];         /* when each kind last alerted (by kind_index) */
};

static struct watch w[MAXCAM];
static int nw, pipe_fd[2] = {-1, -1};
static volatile int quitting;    /* the watchers: stop */
static int with_still = 1;
static char watching[4096];      /* what the watchers were started with, to see whether a change matters */

/* discovery, on a thread of its own: its answer comes down the pipe as a msg with cam -1 */
static pthread_t disc_th;
static int disc_busy, disc_scan, disc_again, disc_pending;
static int gen;                  /* the watchers' generation: a message from an earlier one is dropped */
static volatile int disc_stop;

/* from a camera's thread: what it saw, and whether to tell the owner */
struct msg {
    int cam;                     /* -1: discovery has finished */
    int gen;                     /* the watchers' generation it came from */
    struct onvif_event ev;
    int notify, urgent, still;   /* still: a picture written as still-N.ppm for it */
};

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* is kind in a comma separated list (spaces allowed); "all" has everything */
static int listed(const char *list, const char *kind)
{
    size_t kl = strlen(kind);
    for (const char *p = list; *p;) {
        while (*p == ' ' || *p == ',') p++;
        size_t l = strcspn(p, ",");
        size_t t = l;
        while (t && p[t - 1] == ' ') t--;
        if ((t == kl && !strncasecmp(p, kind, kl)) || (t == 3 && !strncasecmp(p, "all", 3))) return 1;
        p += l;
    }
    return 0;
}

static const char *const kinds[] = {"visitor", "people", "vehicle", "animal", "face", "package", "motion"};
static const char *const words[] = {"Someone at the door", "A person", "A vehicle", "An animal", "A face", "A parcel", "Movement"};
#define NKINDS (int)(sizeof kinds / sizeof kinds[0])

static int kind_index(const char *k)
{
    for (int i = 0; i < NKINDS; i++) if (!strcmp(kinds[i], k)) return i;
    return 15;   /* any other: one slot for them all */
}

/* The camera's picture now, fitted to the notification's size, as still-N.ppm in our folder:
 * written whole and then renamed, as the shell reads it when the notification comes. */
static int take_still(struct watch *wt)
{
    unsigned char *jpg;
    size_t len;
    char err[96], path[600], tmp[620];
    int jw, jh, sc;
    if (!wt->url[0] || !wt->f) return 0;
    if (fetch_get(wt->f, &jpg, &len, err, sizeof err) < 0 ||
        picture_make(wt->pic, jpg, len, wt->still, STILL_W, STILL_H, 0, &jw, &jh, &sc, err, sizeof err) < 0) {
        fetch_close(wt->f);
        fprintf(stderr, "cameras-agent: %s: no still: %s\n", wt->name, err);
        return 0;
    }
    fetch_close(wt->f);   /* not kept open: the next may be hours away */
    snprintf(path, sizeof path, "%s/still-%d.ppm", getenv("T48_APP_DATA") ? getenv("T48_APP_DATA") : ".", wt->num);
    snprintf(tmp, sizeof tmp, "%s.part", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    fprintf(f, "P6\n%d %d\n255\n", STILL_W, STILL_H);
    unsigned char row[STILL_W * 3];
    for (int y = 0; y < STILL_H; y++) {
        for (int x = 0; x < STILL_W; x++) {
            uint32_t p = wt->still[y * STILL_W + x];
            row[x * 3] = (unsigned char)(p >> 16);
            row[x * 3 + 1] = (unsigned char)(p >> 8);
            row[x * 3 + 2] = (unsigned char)p;
        }
        fwrite(row, 1, sizeof row, f);
    }
    int ok = fclose(f) == 0 && rename(tmp, path) == 0;
    if (ok) fprintf(stderr, "cameras-agent: %s: still, from %d x %d\n", wt->name, jw, jh);
    return ok;
}

/* one event: tell the owner if it is a kind they want and not too soon after the last;
 * an alert's still is fetched here, so a slow camera holds up no other */
static void decide(struct watch *wt, const struct onvif_event *ev, struct msg *m)
{
    memset(m, 0, sizeof *m);
    m->cam = (int)(wt - w);
    m->gen = wt->gen;
    m->ev = *ev;
    int k = kind_index(ev->kind);
    if (!ev->on || !listed(wt->kinds, ev->kind)) return;
    long long now = now_ms();
    if (wt->last[k] && now - wt->last[k] < COOLDOWN_MS) return;
    wt->last[k] = now;
    m->notify = 1;
    m->urgent = listed(wt->urgent, ev->kind);
    /* an urgent one opens CCTV on the camera itself: no still to wait for */
    if (!m->urgent && with_still) m->still = take_still(wt);
}

static void *watcher(void *arg)
{
    struct watch *wt = arg;
    char err[128];
    int wait_s = 1, said = 0;
    usleep(100000 * (unsigned)wt->num);   /* not all at once: discovery may be asking too */
    while (!quitting) {
        if (onvif_subscribe(wt->oc, err, sizeof err) < 0) {
            if (quitting) break;
            if (said != 1) fprintf(stderr, "cameras-agent: %s: %s\n", wt->name, err);
            said = 1;
            for (int i = 0; i < wait_s * 10 && !quitting; i++) usleep(100000);
            wait_s = wait_s * 2 > RETRY_MAX_S ? RETRY_MAX_S : wait_s * 2;
            continue;
        }
        fprintf(stderr, "cameras-agent: %s: watching for %s (%s)\n", wt->name, wt->kinds, onvif_where(wt->oc));
        wait_s = 1;
        said = 0;
        while (!quitting) {
            struct onvif_event ev[32];
            int n = onvif_pull(wt->oc, PULL_S, ev, 32, err, sizeof err);
            if (n < 0) {
                if (!quitting) fprintf(stderr, "cameras-agent: %s: %s: subscribing again\n", wt->name, err);
                break;
            }
            for (int i = 0; i < n; i++) {
                struct msg m;
                decide(wt, &ev[i], &m);
                if (write(pipe_fd[1], &m, sizeof m) < 0 && errno != EAGAIN) break;
            }
        }
        onvif_unsubscribe(wt->oc);
    }
    onvif_unsubscribe(wt->oc);
    return NULL;
}

/* one event from a camera, as its thread decided */
static void event(const struct msg *m)
{
    struct watch *wt = &w[m->cam];
    const char *kind = m->ev.kind;
    int k = kind_index(kind), is_urgent = m->urgent;
    fprintf(stderr, "cameras-agent: %s: %s %s\n", wt->name, kind, m->ev.on ? "on" : "off");
    if (!m->notify) return;
    char text[96], action[64], still[32];
    snprintf(still, sizeof still, "still-%d.ppm", wt->num);
    snprintf(text, sizeof text, "%s", k < NKINDS ? words[k] : kind);
    snprintf(action, sizeof action, "cam=%d %s", wt->num, kind);
    /* the same id for the same camera and kind: a new one replaces the last */
    unsigned id = (unsigned)(wt->num * 16 + k);
    t48_note(id, is_urgent ? T48_NOTE_URGENT : T48_NOTE_ALERT,
             !strcmp(kind, "visitor") ? T48_NOTE_SOUND_DOORBELL : T48_NOTE_SOUND_DEFAULT, wt->name, text, action, TTL_S,
             m->still ? still : NULL);
    fprintf(stderr, "cameras-agent: %s: %s: notified (%s%s)\n", wt->name, text, is_urgent ? "urgent" : "alert", m->still ? ", with a still" : "");
}

/* the watchers, from what the files say: those with alerts and an ONVIF address */
static void start_watchers(const struct camcfg_all *all)
{
    quitting = 0;
    nw = 0;
    gen++;
    watching[0] = 0;
    for (int i = 0; i < all->n && nw < MAXCAM; i++) {
        const struct camcfg *c = &all->cam[i];
        char url[700], line[1500];
        if (!c->alerts[0]) continue;
        size_t l = strlen(watching);
        snprintf(line, sizeof line, "%d|%s|%s|%s|%s|%s|%s|%s|%s|%d\n", c->num, c->shown_name, c->onvif, c->user, c->pass, c->alerts,
                 c->urgent, c->picture, c->address, c->picture_query);
        snprintf(watching + l, sizeof watching - l, "%s", line);
        if (!c->onvif[0]) {
            fprintf(stderr, "cameras-agent: %s: no ONVIF address%s%s\n", c->shown_name, c->error[0] ? ": " : " yet", c->error);
            continue;
        }
        camcfg_with_login(c, c->onvif, 0, url, sizeof url);
        struct watch *wt = &w[nw];
        memset(wt, 0, sizeof *wt);
        wt->num = c->num;
        wt->gen = gen;
        snprintf(wt->name, sizeof wt->name, "%s", c->shown_name);
        snprintf(wt->kinds, sizeof wt->kinds, "%s", c->alerts);
        snprintf(wt->urgent, sizeof wt->urgent, "%s", c->urgent);
        if (c->picture[0]) camcfg_with_login(c, c->picture, c->picture_query, wt->url, sizeof wt->url);
        if (with_still && wt->url[0]) {
            wt->f = fetch_new(wt->url);
            wt->pic = picture_new();
            wt->still = malloc((size_t)STILL_W * STILL_H * 4);
            if (!wt->f || !wt->pic || !wt->still) wt->url[0] = 0;
        }
        if (!(wt->oc = onvif_new(url))) { fprintf(stderr, "cameras-agent: %s: not an http:// address\n", wt->name); continue; }
        nw++;
    }
    fprintf(stderr, "cameras-agent: %d camera%s to watch\n", nw, nw == 1 ? "" : "s");
    for (int i = 0; i < nw; i++) {
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256 * 1024);
        pthread_create(&w[i].th, &at, watcher, &w[i]);
        pthread_attr_destroy(&at);
    }
}

/* each thread takes its subscription back as it goes: the cameras have room for only a couple.
 * wait_ms 0: until every one has gone (they are then freed); else no longer than that (leaving). */
static void stop_watchers(int wait_ms)
{
    quitting = 1;
    for (int i = 0; i < nw; i++) {
        onvif_abort(w[i].oc);
        if (w[i].f) fetch_abort(w[i].f);
    }
    long long until = now_ms() + wait_ms;
    for (int i = 0; i < nw; i++) {
        if (!wait_ms) { pthread_join(w[i].th, NULL); continue; }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        long long left = until - now_ms();
        if (left < 0) left = 0;
        ts.tv_sec += left / 1000;
        ts.tv_nsec += (left % 1000) * 1000000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_timedjoin_np(w[i].th, NULL, &ts);
    }
    if (wait_ms) return;
    for (int i = 0; i < nw; i++) {
        onvif_free(w[i].oc);
        fetch_free(w[i].f);
        picture_free(w[i].pic);
        free(w[i].still);
    }
    nw = 0;
}

static void *discovery(void *arg)
{
    (void)arg;
    struct camcfg_all all;
    camcfg_load(NULL, &all);
    discover_run(NULL, &all, disc_scan, disc_again, &disc_stop);
    struct msg m = {.cam = -1};
    if (write(pipe_fd[1], &m, sizeof m) < 0) {}
    return NULL;
}

/* look again, on its thread, unless it is already looking */
static void discover(int scan, int again)
{
    if (disc_busy) { disc_pending = 1; return; }
    disc_busy = 1;
    disc_pending = 0;
    disc_scan = scan, disc_again = again;
    pthread_attr_t at;   /* a small stack: an agent has little memory (8 MB in all) */
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    if (pthread_create(&disc_th, &at, discovery, NULL)) {
        fprintf(stderr, "cameras-agent: cannot look for the cameras: no thread\n");
        disc_busy = 0;
    }
    pthread_attr_destroy(&at);
}

/* the files again: the watchers start again if what they watch has changed; discovery if
 * there is anything new to find */
static void reload(int discover_too)
{
    struct camcfg_all all;
    camcfg_load(NULL, &all);
    char was[sizeof watching];
    snprintf(was, sizeof was, "%s", watching);
    char now[sizeof watching] = "";
    for (int i = 0; i < all.n; i++) {
        const struct camcfg *c = &all.cam[i];
        if (!c->alerts[0]) continue;
        size_t l = strlen(now);
        snprintf(now + l, sizeof now - l, "%d|%s|%s|%s|%s|%s|%s|%s|%s|%d\n", c->num, c->shown_name, c->onvif, c->user, c->pass,
                 c->alerts, c->urgent, c->picture, c->address, c->picture_query);
    }
    if (strcmp(was, now)) {
        fprintf(stderr, "cameras-agent: the cameras have changed\n");
        stop_watchers(0);
        start_watchers(&all);
    }
    if (discover_too && discover_needed(&all, 0)) discover(all.scan != all.found_scan, 0);
}

int main(void)
{
    if (t48_agent_init() < 0) return 1;
    discover_who = "cameras-agent";
    with_still = strcmp(t48_setting("alert_still", "true"), "false") != 0;
    if (pipe2(pipe_fd, O_CLOEXEC) < 0) return 1;
    fcntl(pipe_fd[1], F_SETFL, O_NONBLOCK);
    fcntl(pipe_fd[0], F_SETFL, O_NONBLOCK);
    t48_watch_fd(pipe_fd[0], 0);
    /* the owner's page writes cameras.json beside it and renames it over; the app may write found.json */
    char dir[512];
    camcfg_path(NULL, "", dir, sizeof dir);
    dir[strlen(dir) - 1] = 0;
    int in = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (in >= 0 && inotify_add_watch(in, dir, IN_CLOSE_WRITE | IN_MOVED_TO) >= 0) t48_watch_fd(in, 1);
    struct camcfg_all all;
    camcfg_load(NULL, &all);
    start_watchers(&all);
    discover(1, 1);   /* what is on the network now, and another try for any that failed */
    t48_timer(TIMER_RESCAN, RESCAN_MS, 1);
    t48_event ev;
    while (t48_poll(&ev, -1) >= 0) {
        if (ev.type == T48_EV_QUIT) break;
        if (ev.type == T48_EV_TIMER && ev.id == TIMER_RESCAN) discover(1, 1);
        if (ev.type == T48_EV_FD && ev.id == 1) {
            char b[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
            int cams = 0, found = 0;
            ssize_t k;
            while ((k = read(in, b, sizeof b)) > 0)
                for (char *p = b; p < b + k;) {
                    struct inotify_event *ie = (struct inotify_event *)p;
                    if (ie->len && !strcmp(ie->name, "cameras.json")) cams = 1;
                    if (ie->len && !strcmp(ie->name, "found.json")) found = 1;
                    p += sizeof *ie + ie->len;
                }
            if (cams) fprintf(stderr, "cameras-agent: cameras.json has changed\n");
            if (cams || found) reload(cams);
        }
        if (ev.type == T48_EV_FD && ev.id == 0) {
            struct msg m;
            while (read(pipe_fd[0], &m, sizeof m) == (ssize_t)sizeof m) {
                if (m.cam == -1) {
                    pthread_join(disc_th, NULL);
                    disc_busy = 0;
                    reload(disc_pending);   /* and if the owner changed something meanwhile, again */
                } else if (m.gen == gen && m.cam >= 0 && m.cam < nw) event(&m);
            }
        }
    }
    disc_stop = 1;
    stop_watchers(800);
    fprintf(stderr, "cameras-agent: stopped\n");
    return 0;
}
