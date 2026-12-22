// SPDX-License-Identifier: AGPL-3.0-or-later
/* m17refl: a small M17 reflector for testing the RadioHead app, never for use on
 * a real network. It speaks the reflector side of the M17 Internet Interface
 * (Part II of the M17 specification, ../m17.h) on UDP.
 *
 *   m17refl [-p PORT] [-c CTLPORT]          run the reflector, as M17-TST
 *   m17refl ctl [-c CTLPORT] COMMAND...     send it a command, print the answer
 *
 * What it does:
 *   - takes CONN (and LSTN) for modules A to Z with ACKN, or NACK when told to
 *     refuse; PING every 3 s; forgets a client silent for 30 s; answers DISC
 *   - checks each stream a client sends: every packet's CRC, the LSD the same
 *     in each, SRC the client's callsign, TYPE voice (Codec2 3200, no
 *     encryption), DST everyone (BROADCAST or "M17-TST" and the module),
 *     frame numbers from 0 with none missing, the last frame marked, packets
 *     40 ms apart on average, and the speech: each Codec2 frame decoded, and
 *     at least half of them not silent. It says what it found, one line per
 *     stream
 *   - module Z is a parrot: a stream to it is played back to its sender a
 *     second after it ends, as a new stream
 *   - other streams go to every other client on the module, a legacy
 *     destination made BROADCAST, as a current mrefd does
 *
 * Commands, on 127.0.0.1 CTLPORT (default 17099):
 *   call SRC DST MODULE FILE [CAN]   FILE (8000 Hz 16-bit speech) as Codec2 3200, to every client on MODULE
 *   refuse on|off       refuse connections (NACK)
 *   mute on|off         stop answering and sending anything, as if it had gone
 *   kick                DISC to every client
 *   stats               clients, packets, the last stream checked
 * Every line it prints starts with "m17refl:" and goes to stdout. */
#include <arpa/inet.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../m17.h"
#include "codec2.h"

#define MAXC 8
#define MAXPKTS 9000              /* packets kept for the parrot: 6 minutes */
#define PARROT 'Z'
#define NAME "M17-TST"

struct client {
    int used, listen_only;
    struct sockaddr_in addr;
    char call[16];
    char module;
    long long last;
};

/* a stream coming in, being checked and perhaps kept */
struct instream {
    int active;
    struct client *from;
    struct m17_stream first;
    char src[16], dst[16];
    int n, fn_bad, lsd_changed, crc_bad, last_ok, after_last, loud;
    int next_fn;
    long long t0, t_last;
    struct CODEC2 *dec;
    int nkeep;
    uint8_t (*keep)[M17_PKT_LEN];
};

/* a stream being played out */
struct outstream {
    int active;
    uint8_t (*pkts)[M17_PKT_LEN];
    int n, at;
    long long next;
    char module;
    struct client *only;          /* NULL: every client on the module */
};

static struct client clients[MAXC];
static struct instream in;
static struct outstream out;
static int fd, ctl, refuse, muted;
static unsigned long rx_pkts, tx_pkts, crc_bad_total;
static long pace_us = 40000;   /* between frames played: 40 ms is real time; a sender may be off it ("pace US") */
static char last_check[320] = "none";
static uint8_t me[6];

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
    printf("m17refl: ");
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

static void ctl_to(const struct sockaddr_in *a, const char *magic, int with_me)
{
    uint8_t p[10];
    memcpy(p, magic, 4);
    memcpy(p + 4, me, 6);
    to(a, p, with_me ? 10 : 4);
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

/* ---------- checking a stream ---------- */

static int legacy_dst(const char *dst, char module)
{
    char want[16];
    snprintf(want, sizeof want, "%-8.8s%c", NAME, module);
    return !strcmp(dst, want);
}

static void stream_end(const char *why)
{
    if (!in.active) return;
    in.active = 0;
    struct client *c = in.from;
    uint16_t type = in.first.type;
    int src_ok = c && !strcmp(in.src, c->call);
    int type_ok = (type & M17_TYPE_STREAM) && (type & M17_TYPE_DATA_MASK) == M17_TYPE_VOICE && !(type & M17_TYPE_ENC_MASK);
    int dst_ok = m17_addr_is_broadcast(in.first.dst) || (c && legacy_dst(in.dst, c->module));
    double gap = in.n > 1 ? (in.t_last - in.t0) / 1000.0 / (in.n - 1) : 0;
    int timing_ok = in.n < 3 || (gap > 30 && gap < 50);
    int audio_ok = in.loud * 2 >= in.n * 2;   /* two Codec2 frames a packet: at least half not silent */
    int ok = in.n > 0 && src_ok && type_ok && dst_ok && !in.fn_bad && !in.lsd_changed && !in.crc_bad && in.last_ok && !in.after_last &&
             timing_ok && audio_ok;
    snprintf(last_check, sizeof last_check,
             "stream %s to %s module %c CAN %d: %s; %d packets, source %s, type %s, destination %s, frame numbers bad %d, "
             "LSD changed %d, CRC bad %d, last frame %s, %.1f ms apart, speech in %d of %d frames (%s)",
             in.src, in.dst, c ? c->module : '?', M17_TYPE_CAN(type), ok ? "GOOD" : "BAD", in.n, src_ok ? "good" : "wrong",
             type_ok ? "voice" : "wrong", dst_ok ? "good" : "wrong", in.fn_bad, in.lsd_changed, in.crc_bad,
             in.last_ok ? "good" : "missing", gap, in.loud, in.n * 2, why);
    say("%s", last_check);
    if (c && c->module == PARROT && in.nkeep > 0) {
        /* back to the sender, as a new stream, a second from now */
        free(out.pkts);
        out.pkts = in.keep;
        in.keep = NULL;
        out.n = in.nkeep;
        out.at = 0;
        out.only = c;
        out.module = c->module;
        out.next = now_us() + 1000000;
        out.active = 1;
        uint16_t sid = (uint16_t)(rand() % 0xFFFF + 1);
        for (int i = 0; i < out.n; i++) {
            struct m17_stream s;
            m17_stream_unpack(out.pkts[i], M17_PKT_LEN, &s);
            s.sid = sid;
            if (legacy_dst(in.dst, c->module)) memset(s.dst, 0xFF, 6);
            m17_stream_pack(&s, out.pkts[i]);
        }
        say("parrot: %d packets back to %s in a second", out.n, c->call);
    }
    free(in.keep);
    in.keep = NULL;
    in.nkeep = 0;
    if (in.dec) codec2_destroy(in.dec);
    in.dec = NULL;
}

static void check(struct client *from, const uint8_t *p, int n)
{
    struct m17_stream s;
    if (m17_stream_unpack(p, n, &s) < 0) {
        crc_bad_total++;
        if (in.active && in.from == from) in.crc_bad++;
        return;
    }
    if (!in.active || s.sid != in.first.sid) {
        if (in.active) stream_end("a new stream began");
        memset(&in, 0, sizeof in);
        in.active = 1;
        in.from = from;
        in.first = s;
        m17_addr_decode(s.src, in.src);
        m17_addr_decode(s.dst, in.dst);
        in.t0 = now_us();
        in.keep = malloc(sizeof(*in.keep) * MAXPKTS);
        in.dec = codec2_create(CODEC2_MODE_3200);
        say("stream %s to %s from %s on module %c (stream %04x)", in.src, in.dst, from->call, from->module, s.sid);
    }
    in.t_last = now_us();
    if (in.last_ok) in.after_last++;
    if (in.keep && in.nkeep < MAXPKTS) memcpy(in.keep[in.nkeep++], p, M17_PKT_LEN);
    in.n++;
    if (memcmp(s.dst, in.first.dst, 6) || memcmp(s.src, in.first.src, 6) || s.type != in.first.type || memcmp(s.meta, in.first.meta, 14))
        in.lsd_changed++;
    if ((s.fn & 0x7FFF) != in.next_fn) in.fn_bad++;
    in.next_fn = ((s.fn & 0x7FFF) + 1) & 0x7FFF;
    for (int k = 0; k < 2 && in.dec; k++) {
        short pcm[160];
        double e = 0;
        codec2_decode(in.dec, pcm, s.payload + k * M17_C2_BYTES);
        for (int i = 0; i < 160; i++) e += (double)pcm[i] * pcm[i];
        if (sqrt(e / 160) > 300) in.loud++;   /* about -40 dBFS */
    }
    if (s.fn & M17_FN_LAST) {
        in.last_ok = 1;
        stream_end("last frame");
    }
}

/* to every other client on the module: a legacy destination made BROADCAST */
static void forward(struct client *from, const uint8_t *p, int n)
{
    struct m17_stream s;
    uint8_t q[M17_PKT_LEN];
    char dst[16];
    if (m17_stream_unpack(p, n, &s) < 0) return;
    m17_addr_decode(s.dst, dst);
    if (legacy_dst(dst, from->module)) memset(s.dst, 0xFF, 6);
    m17_stream_pack(&s, q);
    for (int i = 0; i < MAXC; i++)
        if (clients[i].used && &clients[i] != from && clients[i].module == from->module) to(&clients[i].addr, q, sizeof q);
}

/* ---------- playing a stream from a file ---------- */

static void play_file(const char *src, const char *dst, char module, int can, const char *path, char *reply, size_t rn)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(reply, rn, "cannot open %s", path); return; }
    static short pcm[MAXPKTS * 320];
    int ns = (int)fread(pcm, sizeof pcm[0], sizeof pcm / sizeof pcm[0], f);
    fclose(f);
    int np = (ns + 319) / 320;
    if (np < 1) { snprintf(reply, rn, "%s is empty", path); return; }
    memset(pcm + ns, 0, sizeof pcm[0] * (size_t)(np * 320 - ns));
    struct m17_stream s;
    memset(&s, 0, sizeof s);
    if (m17_addr_encode(src, s.src) < 0 || m17_addr_encode(dst, s.dst) < 0) { snprintf(reply, rn, "not a callsign"); return; }
    s.type = M17_TYPE(can);
    s.sid = (uint16_t)(rand() % 0xFFFF + 1);
    struct CODEC2 *enc = codec2_create(CODEC2_MODE_3200);
    free(out.pkts);
    out.pkts = malloc(sizeof(*out.pkts) * (size_t)np);
    for (int i = 0; i < np; i++) {
        codec2_encode(enc, s.payload, pcm + i * 320);
        codec2_encode(enc, s.payload + M17_C2_BYTES, pcm + i * 320 + 160);
        s.fn = (uint16_t)(i | (i == np - 1 ? M17_FN_LAST : 0));
        m17_stream_pack(&s, out.pkts[i]);
    }
    codec2_destroy(enc);
    out.n = np; out.at = 0; out.only = NULL; out.module = module; out.next = now_us(); out.active = 1;
    snprintf(reply, rn, "playing %d packets (%.1f s) from %s to %s on module %c, CAN %d", np, np * 0.04, src, dst, module, can);
    say("%s", reply);
}

static void play_tick(long long now)
{
    while (out.active && now >= out.next) {
        for (int i = 0; i < MAXC; i++) {
            struct client *c = &clients[i];
            if (!c->used || c->module != out.module || (out.only && c != out.only)) continue;
            to(&c->addr, out.pkts[out.at], M17_PKT_LEN);
        }
        out.at++;
        out.next += pace_us;
        if (out.at >= out.n) { out.active = 0; say("played %d packets", out.n); }
    }
}

/* ---------- the protocol ---------- */

static void packet(const uint8_t *p, int n, const struct sockaddr_in *a)
{
    rx_pkts++;
    if (muted) return;
    struct client *c = find(a);
    if ((m17_is(p, n, "CONN") || m17_is(p, n, "LSTN")) && n == 11) {
        char call[16];
        m17_addr_decode(p + 4, call);
        if (refuse || p[10] < 'A' || p[10] > 'Z') {
            ctl_to(a, "NACK", 0);
            if (c) c->used = 0;
            say("refused %s on module %c", call, p[10]);
            return;
        }
        c = add(a);
        if (!c) { ctl_to(a, "NACK", 0); return; }
        snprintf(c->call, sizeof c->call, "%s", call);
        c->module = (char)p[10];
        c->listen_only = m17_is(p, n, "LSTN");
        c->last = now_us();
        ctl_to(a, "ACKN", 0);
        say("linked %s on module %c%s", call, c->module, c->listen_only ? ", listening only" : "");
        return;
    }
    if (!c) return;
    c->last = now_us();
    if (m17_is(p, n, "PONG")) return;
    if (m17_is(p, n, "DISC") && n == 10) {
        ctl_to(a, "DISC", 0);
        say("%s left", c->call);
        c->used = 0;
        return;
    }
    if (m17_is(p, n, "M17 ") && !c->listen_only) {
        check(c, p, n);
        if (c->module != PARROT) forward(c, p, n);
    }
}

static void command(char *cmd, char *reply, size_t rn)
{
    char *argv[8];
    int argc = 0;
    for (char *t = strtok(cmd, " \t\r\n"); t && argc < 8; t = strtok(NULL, " \t\r\n")) argv[argc++] = t;
    if (!argc) { snprintf(reply, rn, "?"); return; }
    if (!strcmp(argv[0], "call") && (argc == 5 || argc == 6)) {
        play_file(argv[1], argv[2], argv[3][0], argc == 6 ? atoi(argv[5]) : 0, argv[4], reply, rn);
    } else if (!strcmp(argv[0], "refuse") && argc == 2) {
        refuse = !strcmp(argv[1], "on");
        snprintf(reply, rn, "refuse %s", refuse ? "on" : "off");
    } else if (!strcmp(argv[0], "pace") && argc == 2) {
        pace_us = atol(argv[1]);
        if (pace_us < 20000 || pace_us > 80000) pace_us = 40000;
        snprintf(reply, rn, "pace %ld us", pace_us);
    } else if (!strcmp(argv[0], "mute") && argc == 2) {
        muted = !strcmp(argv[1], "on");
        snprintf(reply, rn, "mute %s", muted ? "on" : "off");
    } else if (!strcmp(argv[0], "kick")) {
        int k = 0;
        for (int i = 0; i < MAXC; i++)
            if (clients[i].used) { ctl_to(&clients[i].addr, "DISC", 1); clients[i].used = 0; k++; }
        snprintf(reply, rn, "kicked %d", k);
    } else if (!strcmp(argv[0], "stats")) {
        int k = 0;
        for (int i = 0; i < MAXC; i++) k += clients[i].used;
        snprintf(reply, rn, "linked %d, rx %lu, tx %lu, CRC bad %lu, last: %s", k, rx_pkts, tx_pkts, crc_bad_total, last_check);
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
    int port = M17_PORT, ctlport = 17099, i = 1, client = 0;
    if (argc > 1 && !strcmp(argv[1], "ctl")) { client = 1; i = 2; }
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) ctlport = atoi(argv[++i]);
        else { fprintf(stderr, "usage: m17refl [-p PORT] [-c CTLPORT] | m17refl ctl [-c CTLPORT] COMMAND\n"); return 2; }
    }
    if (client) return ctl_client(ctlport, argc - i, argv + i);
    srand((unsigned)time(NULL));
    m17_addr_encode(NAME, me);
    fd = bind_udp("0.0.0.0", port);
    ctl = bind_udp("127.0.0.1", ctlport);
    say("%s listening on %d, commands on 127.0.0.1:%d", NAME, port, ctlport);
    long long next_ping = now_us();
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
        if (in.active && now - in.t_last > 1500000) stream_end("no last frame: timed out");
        play_tick(now);
        if (now >= next_ping) {
            for (int k = 0; k < MAXC; k++) if (clients[k].used) ctl_to(&clients[k].addr, "PING", 1);
            next_ping = now + 3000000;
        }
        for (int k = 0; k < MAXC; k++)
            if (clients[k].used && now - clients[k].last > 30000000) {
                say("%s timed out", clients[k].call);
                clients[k].used = 0;
            }
    }
}
