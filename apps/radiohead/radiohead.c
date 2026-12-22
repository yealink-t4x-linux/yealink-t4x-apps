// SPDX-License-Identifier: AGPL-3.0-or-later
/* radiohead: the RadioHead app. A radio control head for the phone: DMR over IP to
 * a DMR master, with an AMBE vocoder on the USB socket, and M17 over IP to an
 * M17 reflector, with Codec2 in software.
 *
 * Two halves in one program, which talk only RADIO-DESIGN.md's protocol:
 *   - the radio service (svc.c) on its own thread: devices, modes, PTT, the
 *     code plug;
 *   - the front end (ui.c) on the main thread, with the phone: screen, keys,
 *     and what the service asks of the phone (host_* here: a serial port,
 *     the microphone, where the sound goes).
 * Each is joined to the other by a socket, so either can become its own
 * process without changing what is said between them. */
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "audio.h"
#include "ipc.h"
#include "jw.h"
#include "svc.h"
#include "t48.h"
#include "ui.h"

static struct ipc host;            /* the main thread's end of the service's requests */
static int svc_ui_fd, svc_host_fd;
static char codeplug[512];
static int host_paused;

static void *service(void *arg)
{
    (void)arg;
    svc_main(svc_ui_fd, svc_host_fd, codeplug);
    close(svc_ui_fd);
    close(svc_host_fd);
    return NULL;
}

/* ---------- what the service asks of the phone ---------- */

static void host_reply(const char *json, int fd)
{
    ipc_send(&host, json, strlen(json), fd);
}

static int contains(const char *hay, const char *needle)
{
    if (!needle[0]) return 1;
    for (; *hay; hay++) {
        const char *a = hay, *b = needle;
        while (*a && *b && (*a | 32) == (*b | 32)) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}

static void port_open(const char *m, const char *e)
{
    unsigned vid = (unsigned)jr_int_or(m, e, "vid", 0), pid = (unsigned)jr_int_or(m, e, "pid", 0);
    char product[32] = "";
    jr_str(m, e, "product", product, sizeof product);
    const t48_port *list;
    int n = t48_ports_ok() ? t48_ports(&list) : 0;
    for (int i = 0; i < n; i++) {
        const t48_port *p = &list[i];
        if ((vid && p->vid != vid) || (pid && p->pid != pid) || !contains(p->product, product)) continue;
        int fd = t48_port_open(p->id);
        if (fd < 0) continue;
        fprintf(stderr, "radiohead: gave the service %s (%04x:%04x %s)\n", p->name, p->vid, p->pid, p->product);
        host_reply("{\"type\":\"port\",\"ok\":true}\n", fd);
        close(fd);
        return;
    }
    host_reply("{\"type\":\"port\",\"ok\":false,\"code\":\"not_found\"}\n", -1);
}

static void host_message(char *m, size_t len)
{
    const char *e = m + len;
    char type[24], r[16];
    if (!jr_str(m, e, "type", type, sizeof type)) return;
    if (!strcmp(type, "port_open")) {
        port_open(m, e);
    } else if (!strcmp(type, "mic")) {
        if (jr_bool_or(m, e, "on", 0)) t48_mic_open();
        else t48_mic_close();
    } else if (!strcmp(type, "route") && jr_str(m, e, "route", r, sizeof r)) {
        ui_route_changed(r);
        if (t48_phone_keys())
            t48_audio_route(!strcmp(r, "handset") ? T48_ROUTE_HANDSET : !strcmp(r, "headset") ? T48_ROUTE_HEADSET : T48_ROUTE_SPEAKER);
    } else if (!strcmp(type, "volume")) {
        play_volume((int)jr_int_or(m, e, "level", 12));
    } else if (!strcmp(type, "paused")) {
        host_paused = 1;
    }
}

static void host_read(void)
{
    size_t len;
    char *m;
    if (ipc_read(&host) < 0) return;
    while ((m = ipc_next(&host, &len))) host_message(m, len);
}

void host_pause(void)
{
    /* the service ends TX and the session; give it a moment to say so */
    host_paused = 0;
    host_reply("{\"type\":\"pause\"}\n", -1);
    long long until = t48_now_ms() + 300;
    while (!host_paused && t48_now_ms() < until) {
        struct pollfd p = {host.fd, POLLIN, 0};
        if (poll(&p, 1, 50) > 0) host_read();
    }
    t48_mic_close();
}

void host_resume(void) { host_reply("{\"type\":\"resume\"}\n", -1); }

int main(void)
{
    int ui_pair[2], host_pair[2];
    if (t48_app_init() < 0) return 1;
    const char *dir = getenv("T48_APP_DATA");
    if (!dir) dir = getenv("HOME");
    snprintf(codeplug, sizeof codeplug, "%s/codeplug.json", dir ? dir : ".");
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ui_pair) < 0 ||
        socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, host_pair) < 0) {
        perror("radiohead: socketpair");
        return 1;
    }
    svc_ui_fd = ui_pair[1];
    svc_host_fd = host_pair[1];
    ipc_init(&host, host_pair[0]);
    pthread_t th;
    if (pthread_create(&th, NULL, service, NULL) != 0) { perror("radiohead: thread"); return 1; }

    ui_start(ui_pair[0], dir ? dir : ".");
    t48_watch_fd(host.fd, UI_FD_HOST);
    for (;;) {
        t48_event ev;
        int r = t48_poll(&ev, -1);
        if (r < 0) break;
        if (ev.type == T48_EV_FD && ev.id == UI_FD_HOST) { host_read(); continue; }
        if (ev.type == T48_EV_PORT) { host_reply("{\"type\":\"ports_changed\"}\n", -1); continue; }
        if (ev.type == T48_EV_QUIT) break;
        if (ui_event(&ev)) break;
    }
    ui_stop();
    close(ui_pair[0]);          /* the service sees the UI go, and stops */
    pthread_join(th, NULL);
    t48_lamps_release(0xF);
    return 0;
}
