// SPDX-License-Identifier: AGPL-3.0-or-later
/* cameras-agent: CCTV's agent (API level 12, the firmware's
 * docs/app-protocol.md#agents). The shell runs it in the background while the
 * owner lets it. It watches each camera that has "Alert on" set, over ONVIF
 * (onvif.c), and turns what they see into notifications: the doorbell is
 * urgent, so the phone opens that camera by itself; a person, a vehicle or
 * movement is an alert, with a banner. Opening one opens CCTV on that camera
 * (OPENED's action, "cam=N KIND"). One thread a camera; the main thread
 * alone talks to the shell. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "onvif.h"
#include "t48.h"

#define MAXCAM 4
#define PULL_S 20
#define RETRY_MAX_S 60
#define COOLDOWN_MS 30000       /* the same camera and kind alert at most this often */
#define TTL_S (6 * 3600)        /* listed this long unless seen */

struct watch {
    int num;                    /* the camera's number in the settings, 1 to 4 */
    char name[64];
    char kinds[128];            /* "Alert on": short names, comma separated; "all" for every kind */
    onvif_cam *oc;
    pthread_t th;
    long long last[16];         /* when each kind last alerted (by kind_index) */
};

static struct watch w[MAXCAM];
static int nw, pipe_fd[2] = {-1, -1};
static volatile int quitting;
static char urgent[128];

struct msg { int cam; struct onvif_event ev; };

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

static void *watcher(void *arg)
{
    struct watch *wt = arg;
    char err[128];
    int wait_s = 1, said = 0;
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
                struct msg m = {(int)(wt - w), ev[i]};
                if (write(pipe_fd[1], &m, sizeof m) < 0 && errno != EAGAIN) break;
            }
        }
        onvif_unsubscribe(wt->oc);
    }
    onvif_unsubscribe(wt->oc);
    return NULL;
}

/* one event from a camera: a notification, if the owner wants this kind and it is not too soon */
static void event(const struct msg *m)
{
    struct watch *wt = &w[m->cam];
    const char *kind = m->ev.kind;
    int k = kind_index(kind);
    fprintf(stderr, "cameras-agent: %s: %s %s\n", wt->name, kind, m->ev.on ? "on" : "off");
    if (!m->ev.on || !listed(wt->kinds, kind)) return;
    long long now = now_ms();
    if (wt->last[k] && now - wt->last[k] < COOLDOWN_MS) return;
    wt->last[k] = now;
    int is_urgent = listed(urgent, kind);
    char text[96], action[64];
    snprintf(text, sizeof text, "%s", k < NKINDS ? words[k] : kind);
    snprintf(action, sizeof action, "cam=%d %s", wt->num, kind);
    /* the same id for the same camera and kind: a new one replaces the last */
    unsigned id = (unsigned)(wt->num * 16 + k);
    t48_note(id, is_urgent ? T48_NOTE_URGENT : T48_NOTE_ALERT,
             !strcmp(kind, "visitor") ? T48_NOTE_SOUND_DOORBELL : T48_NOTE_SOUND_DEFAULT, wt->name, text, action, TTL_S);
    fprintf(stderr, "cameras-agent: %s: %s: notified (%s)\n", wt->name, text, is_urgent ? "urgent" : "alert");
}

int main(void)
{
    if (t48_agent_init() < 0) return 1;
    snprintf(urgent, sizeof urgent, "%s", t48_setting("alert_urgent", "visitor"));
    for (int i = 0; i < MAXCAM; i++) {
        char key[24], url[512], def[16];
        snprintf(key, sizeof key, "cam%d_alerts", i + 1);
        const char *kl = t48_setting(key, "");
        while (*kl == ' ') kl++;
        if (!*kl) continue;
        snprintf(key, sizeof key, "cam%d_onvif", i + 1);
        const char *setting = t48_setting(key, "");
        snprintf(key, sizeof key, "cam%d_rtsp", i + 1);
        const char *rtsp = t48_setting(key, "");
        snprintf(key, sizeof key, "cam%d_name", i + 1);
        snprintf(def, sizeof def, "Camera %d", i + 1);
        const char *name = t48_setting(key, def);
        if (onvif_url(setting, rtsp, url, sizeof url) < 0) {
            fprintf(stderr, "cameras-agent: %s: no ONVIF address, and no stream URL to find one from\n", *name ? name : def);
            continue;
        }
        struct watch *wt = &w[nw];
        wt->num = i + 1;
        snprintf(wt->name, sizeof wt->name, "%s", *name ? name : def);
        snprintf(wt->kinds, sizeof wt->kinds, "%s", kl);
        if (!(wt->oc = onvif_new(url))) { fprintf(stderr, "cameras-agent: %s: not an http:// address\n", wt->name); continue; }
        nw++;
    }
    fprintf(stderr, "cameras-agent: %d camera%s to watch\n", nw, nw == 1 ? "" : "s");
    if (pipe2(pipe_fd, O_CLOEXEC) < 0) return 1;
    fcntl(pipe_fd[1], F_SETFL, O_NONBLOCK);
    t48_watch_fd(pipe_fd[0], 0);
    for (int i = 0; i < nw; i++) {
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256 * 1024);
        pthread_create(&w[i].th, &at, watcher, &w[i]);
        pthread_attr_destroy(&at);
    }
    t48_event ev;
    while (t48_poll(&ev, -1) >= 0) {
        if (ev.type == T48_EV_QUIT) break;
        if (ev.type == T48_EV_FD) {
            struct msg m;
            if (read(pipe_fd[0], &m, sizeof m) == (ssize_t)sizeof m && m.cam >= 0 && m.cam < nw) event(&m);
        }
    }
    /* each thread takes its subscription back as it goes: the cameras have room for only a couple */
    quitting = 1;
    for (int i = 0; i < nw; i++) onvif_abort(w[i].oc);
    long long until = now_ms() + 800;
    for (int i = 0; i < nw; i++) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        long long left = until - now_ms();
        if (left < 0) left = 0;
        ts.tv_sec += left / 1000;
        ts.tv_nsec += (left % 1000) * 1000000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_timedjoin_np(w[i].th, NULL, &ts);
    }
    fprintf(stderr, "cameras-agent: stopped\n");
    return 0;
}
