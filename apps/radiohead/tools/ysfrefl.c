// SPDX-License-Identifier: AGPL-3.0-or-later
/* ysfrefl: a small YSF reflector for testing the RadioHead app, never for use on
 * a real network. It speaks the reflector side of what YSFReflector and
 * YSFGateway speak (../ysf.h) on UDP.
 *
 *   ysfrefl [-p PORT] [-c CTLPORT]          run the reflector, as YSF-TST
 *   ysfrefl ctl [-c CTLPORT] COMMAND...     send it a command, print the answer
 *
 * What it does:
 *   - answers a poll (YSFP) with its own, which links the client; forgets a
 *     client silent for 60 s; YSFU unlinks
 *   - checks each transmission a client sends: every frame's FICH good, a
 *     header first with CSD1 "ALL" and the gateway's callsign as source, then
 *     V/D mode 2 frames numbered 0 to the frame total and round again, each
 *     DCH good (frame 0 the destination, 1 the source), each voice channel's
 *     triplets agreeing, frames 100 ms apart on average, and a terminator
 *     with the end bit. It says what it found, one line per transmission
 *   - plays each transmission back to its sender a second after it ends, as
 *     YSFParrot does (parrot off: passes it to every other client instead)
 *
 * Commands, on 127.0.0.1 CTLPORT (default 42099):
 *   call SRC SECONDS [vw]   a call from SRC to everyone: V/D mode 2 (or Voice Wide) frames
 *   parrot on|off           play back to the sender, or pass on to the others
 *   mute on|off             stop answering and sending anything, as if it had gone
 *   kick                    YSFU to every client
 *   stats                   clients, packets, the last transmission checked
 * Every line it prints starts with "ysfrefl:" and goes to stdout. */
#include <arpa/inet.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../ysf.h"

#define MAXC 8
#define MAXFRAMES 3000            /* kept for the parrot: 5 minutes */
#define NAME "YSF-TST"

struct client {
    int used;
    struct sockaddr_in addr;
    char call[16];
    long long last;
};

/* a transmission coming in, being checked and kept */
static struct {
    int active;
    struct client *from;
    char src[16], dst[16], gateway[16];
    int n, header_ok, header_first, fich_bad, not_vd2, fn_bad, dch_bad, vch_mended, term_ok, end_bit, after_end, dg;
    int next_fn, ft, count_bad, next_count;
    long long t0, t_last;
    long long c0, c_last, c_gap;  /* the communications frames: the first, the last, the longest gap */
    int nc;
    int nkeep;
    uint8_t (*keep)[YSF_NET_LEN];
} in;

/* a transmission being played out */
static struct {
    int active;
    uint8_t (*pkts)[YSF_NET_LEN];
    int n, at;
    long long next;
    struct client *only;          /* NULL: every client */
} out;

static struct client clients[MAXC];
static int fd, ctl, muted, parrot = 1;
static unsigned long rx_pkts, tx_pkts;
static long pace_us = 100000;   /* between frames played: 100 ms is real time; a sender may be off it ("pace US") */
static char last_check[400] = "none";

static long long now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("ysfrefl: ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static void to(const struct sockaddr_in *a, const void *p, size_t n)
{
    if (muted) return;
    sendto(fd, p, n, 0, (const struct sockaddr *)a, sizeof *a);
    tx_pkts++;
}

static struct client *find(const struct sockaddr_in *a)
{
    for (int i = 0; i < MAXC; i++)
        if (clients[i].used && clients[i].addr.sin_addr.s_addr == a->sin_addr.s_addr && clients[i].addr.sin_port == a->sin_port)
            return &clients[i];
    return NULL;
}

static struct client *add(const struct sockaddr_in *a)
{
    struct client *c = find(a);
    if (c) return c;
    for (int i = 0; i < MAXC; i++)
        if (!clients[i].used) {
            memset(&clients[i], 0, sizeof clients[i]);
            clients[i].used = 1;
            clients[i].addr = *a;
            return &clients[i];
        }
    return NULL;
}

static void trim(char *s, const uint8_t *p, int n)
{
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == 0)) n--;
    for (int i = 0; i < n; i++) s[i] = p[i] >= 0x20 && p[i] < 0x7F ? (char)p[i] : '?';
    s[n] = 0;
}

/* ---------- checking a transmission ---------- */

static void tx_end(const char *why)
{
    if (!in.active) return;
    in.active = 0;
    struct client *c = in.from;
    /* the voice frames' pace: the header goes at once, the first voice frame once the vocoder has five */
    double gap = in.nc > 1 ? (in.c_last - in.c0) / 1000.0 / (in.nc - 1) : 0;
    int timing_ok = in.nc < 3 || (gap > 80 && gap < 120);
    int src_ok = c && !strcmp(in.gateway, c->call) && !strcmp(in.src, c->call);
    int ok = in.n > 2 && src_ok && in.header_ok && in.header_first && !in.fich_bad && !in.not_vd2 && !in.fn_bad && !in.dch_bad &&
             !in.vch_mended && in.term_ok && in.end_bit && !in.after_end && !in.count_bad && timing_ok;
    snprintf(last_check, sizeof last_check,
             "transmission %s to %s DG-ID %d: %s; %d frames, source %s, header %s, FICH bad %d, not V/D mode 2 %d, frame numbers "
             "bad %d, DCH bad %d, voice bits mended %d, counts bad %d, terminator %s, end bit %s, %.1f ms apart, at most %lld (%s)",
             in.src, in.dst, in.dg, ok ? "GOOD" : "BAD", in.n, src_ok ? "good" : "wrong",
             in.header_ok && in.header_first ? "good" : "wrong", in.fich_bad, in.not_vd2, in.fn_bad, in.dch_bad, in.vch_mended,
             in.count_bad, in.term_ok ? "good" : "missing", in.end_bit ? "good" : "missing", gap, in.c_gap / 1000, why);
    say("%s", last_check);
    if (parrot && c && in.nkeep > 0) {
        free(out.pkts);
        out.pkts = in.keep;
        in.keep = NULL;
        out.n = in.nkeep;
        out.at = 0;
        out.only = c;
        out.next = now_us() + 1000000;
        out.active = 1;
        say("parrot: %d frames back to %s in a second", out.n, c->call);
    }
    free(in.keep);
    in.keep = NULL;
    in.nkeep = 0;
}

static void check(struct client *from, const uint8_t *p, int n)
{
    struct ysf_packet k;
    if (ysf_packet_unpack(p, n, &k) < 0) return;
    if (in.active && strcmp(k.src, in.src)) tx_end("another began");
    if (!in.active) {
        memset(&in, 0, sizeof in);
        in.active = 1;
        in.from = from;
        snprintf(in.src, sizeof in.src, "%s", k.src);
        snprintf(in.dst, sizeof in.dst, "%s", k.dst);
        snprintf(in.gateway, sizeof in.gateway, "%s", k.gateway);
        in.t0 = now_us();
        in.keep = malloc(sizeof(*in.keep) * MAXFRAMES);
        say("transmission %s to %s from %s", in.src, in.dst, from->call);
    }
    in.t_last = now_us();
    if (in.end_bit) in.after_end++;
    if (in.keep && in.nkeep < MAXFRAMES) memcpy(in.keep[in.nkeep++], p, YSF_NET_LEN);
    if (k.count != (in.next_count & 0x7F)) in.count_bad++;
    in.next_count = k.count + 1;
    struct ysf_fich f;
    if (ysf_fich_get(k.frame, &f) < 0) { in.fich_bad++; in.n++; return; }
    if (in.n == 0) in.header_first = f.fi == YSF_FI_HEADER;
    in.n++;
    if (f.fi == YSF_FI_HEADER || f.fi == YSF_FI_TERM) {
        uint8_t c1[20], c2[20];
        char dst[16], src[16];
        int good = ysf_csd_get(k.frame, c1, c2) == 3;
        trim(dst, c1, 10);
        trim(src, c1 + 10, 10);
        good = good && !strcmp(dst, "ALL") && from && !strcmp(src, from->call);
        if (f.fi == YSF_FI_HEADER) { in.header_ok = good; in.dg = f.sq; in.ft = f.ft; }
        else in.term_ok = good && k.end;
    } else if (f.fi == YSF_FI_COMM) {
        long long t = now_us();
        if (in.nc++ == 0) in.c0 = t;
        else if (t - in.c_last > in.c_gap) in.c_gap = t - in.c_last;
        in.c_last = t;
        if (f.dt != YSF_DT_VD2) { in.not_vd2++; }
        else {
            if (f.fn != in.next_fn || f.ft != in.ft) in.fn_bad++;
            in.next_fn = f.fn >= f.ft ? 0 : f.fn + 1;
            uint8_t dch[10];
            char text[16];
            if (ysf_dch_get(k.frame, dch) < 0) in.dch_bad++;
            else {
                trim(text, dch, 10);
                if ((f.fn == 0 && strcmp(text, "ALL")) || (f.fn == 1 && strcmp(text, in.src))) in.dch_bad++;
            }
            for (int i = 0; i < YSF_VOICE; i++) {
                uint8_t a[YSF_AMBE];
                in.vch_mended += ysf_vch_get(k.frame, i, a);
            }
        }
    }
    if (k.end) { in.end_bit = 1; tx_end("end bit"); }
}

/* to every other client */
static void forward(struct client *from, const uint8_t *p, int n)
{
    for (int i = 0; i < MAXC; i++)
        if (clients[i].used && &clients[i] != from) to(&clients[i].addr, p, (size_t)n);
}

/* ---------- a call of its own ---------- */

static void make_call(const char *src, double seconds, int vw, char *reply, size_t rn)
{
    int frames = (int)(seconds * 10);
    if (frames < 1 || frames > MAXFRAMES - 2) { snprintf(reply, rn, "1 to %d seconds", (MAXFRAMES - 2) / 10); return; }
    free(out.pkts);
    out.pkts = malloc(sizeof(*out.pkts) * (size_t)(frames + 2));
    struct ysf_packet k;
    struct ysf_fich f;
    memset(&k, 0, sizeof k);
    snprintf(k.gateway, sizeof k.gateway, "%s", src);
    snprintf(k.src, sizeof k.src, "%s", src);
    snprintf(k.dst, sizeof k.dst, "ALL");
    int n = 0;
    for (int i = 0; i < frames + 2; i++) {
        int fi = i == 0 ? YSF_FI_HEADER : i == frames + 1 ? YSF_FI_TERM : YSF_FI_COMM;
        memset(&f, 0, sizeof f);
        memset(k.frame, 0, sizeof k.frame);
        f.fi = fi; f.cs = 2; f.ft = 6; f.fn = fi == YSF_FI_COMM ? (i - 1) % 7 : 0; f.voip = 1; f.dt = vw ? YSF_DT_VW : YSF_DT_VD2;
        ysf_sync_put(k.frame);
        ysf_fich_put(k.frame, &f);
        if (fi != YSF_FI_COMM) {
            uint8_t c1[20], c2[20];
            memset(c1, ' ', 20); memset(c2, ' ', 20);
            memcpy(c1, "ALL", 3);
            memcpy(c1 + 10, src, strlen(src) > 10 ? 10 : strlen(src));
            ysf_csd_put(k.frame, c1, c2);
        } else if (!vw) {
            uint8_t dch[10];
            memset(dch, ' ', 10);
            if (f.fn == 1) memcpy(dch, src, strlen(src) > 10 ? 10 : strlen(src));
            ysf_dch_put(k.frame, dch);
            for (int v = 0; v < YSF_VOICE; v++) {
                uint8_t a[YSF_AMBE];
                ysf_ambe_frame((uint32_t)(i * 5 + v) & 0xFFF, 0x5A5, 0x1234567, a);   /* any words: the fake vocoder decodes them all */
                ysf_vch_put(k.frame, v, a);
            }
        }
        k.count = i;
        k.end = fi == YSF_FI_TERM;
        ysf_packet_pack(&k, out.pkts[n++]);
    }
    out.n = n; out.at = 0; out.only = NULL; out.next = now_us(); out.active = 1;
    snprintf(reply, rn, "calling: %d frames (%.1f s) from %s, %s", n, frames * 0.1, src, vw ? "Voice Wide" : "V/D mode 2");
    say("%s", reply);
}

static void play_tick(long long now)
{
    while (out.active && now >= out.next) {
        for (int i = 0; i < MAXC; i++) {
            struct client *c = &clients[i];
            if (!c->used || (out.only && c != out.only)) continue;
            to(&c->addr, out.pkts[out.at], YSF_NET_LEN);
        }
        out.at++;
        out.next += pace_us;
        if (out.at >= out.n) { out.active = 0; say("played %d frames", out.n); }
    }
}

/* ---------- the protocol ---------- */

static void packet(const uint8_t *p, int n, const struct sockaddr_in *a)
{
    rx_pkts++;
    if (muted || n < 4) return;
    struct client *c = find(a);
    if (!memcmp(p, "YSFP", 4) && n >= 14) {
        char call[16];
        trim(call, p + 4, 10);
        if (!c) {
            c = add(a);
            if (!c) return;
            snprintf(c->call, sizeof c->call, "%s", call);
            say("linked %s", call);
        }
        c->last = now_us();
        uint8_t r[14];
        ysf_ctl_pack("YSFP", NAME, r);
        to(a, r, sizeof r);
        return;
    }
    if (!c) return;
    c->last = now_us();
    if (!memcmp(p, "YSFU", 4)) {
        say("%s left", c->call);
        c->used = 0;
        return;
    }
    if (!memcmp(p, "YSFD", 4) && n == YSF_NET_LEN) {
        check(c, p, n);
        if (!parrot) forward(c, p, n);
    }
}

static void command(char *cmd, char *reply, size_t rn)
{
    char *argv[8];
    int argc = 0;
    for (char *t = strtok(cmd, " \t\r\n"); t && argc < 8; t = strtok(NULL, " \t\r\n")) argv[argc++] = t;
    if (!argc) { snprintf(reply, rn, "?"); return; }
    if (!strcmp(argv[0], "call") && (argc == 3 || argc == 4)) {
        make_call(argv[1], atof(argv[2]), argc == 4 && !strcmp(argv[3], "vw"), reply, rn);
    } else if (!strcmp(argv[0], "parrot") && argc == 2) {
        parrot = !strcmp(argv[1], "on");
        snprintf(reply, rn, "parrot %s", parrot ? "on" : "off");
    } else if (!strcmp(argv[0], "pace") && argc == 2) {
        pace_us = atol(argv[1]);
        if (pace_us < 50000 || pace_us > 200000) pace_us = 100000;
        snprintf(reply, rn, "pace %ld us", pace_us);
    } else if (!strcmp(argv[0], "mute") && argc == 2) {
        muted = !strcmp(argv[1], "on");
        snprintf(reply, rn, "mute %s", muted ? "on" : "off");
    } else if (!strcmp(argv[0], "kick")) {
        int k = 0;
        uint8_t u[14];
        ysf_ctl_pack("YSFU", NAME, u);
        for (int i = 0; i < MAXC; i++)
            if (clients[i].used) { to(&clients[i].addr, u, sizeof u); clients[i].used = 0; k++; }
        snprintf(reply, rn, "kicked %d", k);
    } else if (!strcmp(argv[0], "stats")) {
        int k = 0;
        for (int i = 0; i < MAXC; i++) k += clients[i].used;
        snprintf(reply, rn, "linked %d, rx %lu, tx %lu, last: %s", k, rx_pkts, tx_pkts, last_check);
    } else {
        snprintf(reply, rn, "unknown command");
    }
    say("command: %s", reply);
}

static int bind_udp(const char *addr, int port)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, addr, &a.sin_addr);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); exit(1); }
    return s;
}

static int ctl_client(int port, int argc, char **argv)
{
    char msg[512] = "", reply[700];
    for (int i = 0; i < argc; i++) {
        strncat(msg, argv[i], sizeof msg - strlen(msg) - 2);
        strcat(msg, " ");
    }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    sendto(s, msg, strlen(msg), 0, (struct sockaddr *)&a, sizeof a);
    struct pollfd p = {s, POLLIN, 0};
    if (poll(&p, 1, 3000) <= 0) { fprintf(stderr, "no answer\n"); return 1; }
    ssize_t r = recv(s, reply, sizeof reply - 1, 0);
    if (r < 0) return 1;
    reply[r] = 0;
    printf("%s\n", reply);
    return 0;
}

int main(int argc, char **argv)
{
    int port = 42000, ctlport = 42099, i = 1, client = 0;
    if (argc > 1 && !strcmp(argv[1], "ctl")) { client = 1; i = 2; }
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) ctlport = atoi(argv[++i]);
        else { fprintf(stderr, "usage: ysfrefl [-p PORT] [-c CTLPORT] | ysfrefl ctl [-c CTLPORT] COMMAND\n"); return 2; }
    }
    if (client) return ctl_client(ctlport, argc - i, argv + i);
    srand((unsigned)time(NULL));
    fd = bind_udp("0.0.0.0", port);
    ctl = bind_udp("127.0.0.1", ctlport);
    say("%s listening on %d, commands on 127.0.0.1:%d", NAME, port, ctlport);
    for (;;) {
        struct pollfd p[2] = {{fd, POLLIN, 0}, {ctl, POLLIN, 0}};
        poll(p, 2, out.active ? 5 : 100);
        long long now = now_us();
        if (p[0].revents & POLLIN) {
            uint8_t b[1024];
            struct sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t r = recvfrom(fd, b, sizeof b, 0, (struct sockaddr *)&a, &al);
            if (r > 0) packet(b, (int)r, &a);
        }
        if (p[1].revents & POLLIN) {
            char b[512], reply[700];
            struct sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t r = recvfrom(ctl, b, sizeof b - 1, 0, (struct sockaddr *)&a, &al);
            if (r > 0) {
                b[r] = 0;
                command(b, reply, sizeof reply);
                sendto(ctl, reply, strlen(reply), 0, (struct sockaddr *)&a, al);
            }
        }
        if (in.active && now - in.t_last > 1500000) tx_end("no terminator: timed out");
        play_tick(now);
        for (int k = 0; k < MAXC; k++)
            if (clients[k].used && now - clients[k].last > 60000000) {
                say("%s timed out", clients[k].call);
                clients[k].used = 0;
            }
    }
}
