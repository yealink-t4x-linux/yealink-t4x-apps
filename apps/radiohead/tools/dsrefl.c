// SPDX-License-Identifier: AGPL-3.0-or-later
/* dsrefl: a small D-STAR reflector for testing the RadioHead app, never for use
 * on a real network. It speaks the reflector side of DExtra and DCS
 * (../dstar.h) on UDP, as XLX000.
 *
 *   dsrefl [-x DEXTRAPORT] [-d DCSPORT] [-c CTLPORT]   run the reflector
 *   dsrefl ctl [-c CTLPORT] COMMAND...                 send it a command, print the answer
 *
 * What it does:
 *   - takes a link to modules A to Z with ACK (NAK when told to refuse);
 *     sends a keepalive every 5 s; forgets a client silent for 60 s; an unlink
 *     unlinks
 *   - checks each transmission a client sends: a header first whose CRC is
 *     good, MY the client's callsign, RPT1 it and its module, RPT2 XLX000
 *     and the module linked; frames numbered 0 to 20 and round with none
 *     missing, the sync in each frame 0, the slow data's message, the last
 *     frame marked with the end pattern, frames 20 ms apart on average; for
 *     DCS the header the same in every packet and the count going up by one.
 *     It says what it found, one line per transmission
 *   - module Z is a parrot: a transmission to it is played back to its
 *     sender a second after it ends; others go to every other client on the
 *     module, in its own protocol
 *
 * Commands, on 127.0.0.1 CTLPORT (default 30099):
 *   call SRC MODULE SECONDS [TEXT]   a call from SRC to everyone on MODULE, with TEXT as its message
 *   refuse on|off          refuse links (NAK)
 *   mute on|off            stop answering and sending anything, as if it had gone
 *   kick                   unlink every client
 *   stats                  clients, packets, the last transmission checked
 * Every line it prints starts with "dsrefl:" and goes to stdout. */
#include <arpa/inet.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../dstar.h"

#define MAXC 8
#define MAXFRAMES 15000           /* kept for the parrot: 5 minutes */
#define NAME "XLX000"
#define PARROT 'Z'

struct client {
    int used;
    enum ds_proto proto;
    struct sockaddr_in addr;
    char call[16];
    char module, refl_module;
    long long last;
};

struct pkt { int len; uint8_t b[100]; };

/* a transmission coming in, being checked and kept */
static struct {
    int active;
    struct client *from;
    uint16_t stream;
    struct ds_header h;
    int header_ok, header_first, header_changed, n, seq_bad, next_seq, sync_bad, last_ok, after_last, count_bad;
    uint32_t next_count;
    struct ds_slow_rx text;
    char dcs_text[DS_TEXT + 1];
    long long t0, t_last;
    int nkeep;
    struct pkt *keep;
} in;

/* a transmission being played out */
static struct {
    int active;
    struct pkt *pkts;
    int n, at;
    long long next;
    char module;
    struct client *only;
    enum ds_proto proto;          /* what the packets are */
} out;

static struct client clients[MAXC];
static int fdx, fdd, ctl, refuse, muted;
static unsigned long rx_pkts, tx_pkts, crc_bad_total;
static long pace_us = 20000;   /* between frames played: 20 ms is real time; a sender may be off it ("pace US") */
static char last_check[500] = "none";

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
    printf("dsrefl: ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static void to(const struct client *c, const void *p, size_t n)
{
    if (muted) return;
    sendto(c->proto == DS_DCS ? fdd : fdx, p, n, 0, (const struct sockaddr *)&c->addr, sizeof c->addr);
    tx_pkts++;
}

static struct client *find(enum ds_proto proto, const struct sockaddr_in *a)
{
    for (int i = 0; i < MAXC; i++)
        if (clients[i].used && clients[i].proto == proto && clients[i].addr.sin_addr.s_addr == a->sin_addr.s_addr &&
            clients[i].addr.sin_port == a->sin_port)
            return &clients[i];
    return NULL;
}

static struct client *add(enum ds_proto proto, const struct sockaddr_in *a)
{
    struct client *c = find(proto, a);
    if (c) return c;
    for (int i = 0; i < MAXC; i++)
        if (!clients[i].used) {
            memset(&clients[i], 0, sizeof clients[i]);
            clients[i].used = 1;
            clients[i].proto = proto;
            clients[i].addr = *a;
            return &clients[i];
        }
    return NULL;
}

/* ---------- checking a transmission ---------- */

static void tx_end(const char *why)
{
    if (!in.active) return;
    in.active = 0;
    struct client *c = in.from;
    double gap = in.n > 2 ? (in.t_last - in.t0) / 1000.0 / (in.n - 1) : 0;
    int timing_ok = in.n < 10 || (gap > 15 && gap < 25);
    char my[9], rpt1[9], rpt2[9], ur[9], want1[9], want2[9], text[DS_TEXT + 1];
    ds_trim(my, in.h.my, 8);
    memcpy(rpt1, in.h.rpt1, 9); memcpy(rpt2, in.h.rpt2, 9);
    ds_trim(ur, in.h.ur, 8);
    ds_field(want1, 8, c ? c->call : "", c ? c->module : 0);
    ds_field(want2, 8, NAME, c ? c->refl_module : 0);
    int names_ok = c && !strcmp(my, c->call) && !strcmp(rpt1, want1) && !strcmp(rpt2, want2);
    if (in.text.parts == 15) ds_trim(text, in.text.text, DS_TEXT);
    else snprintf(text, sizeof text, "%s", in.dcs_text[0] ? "(none in slow data)" : "");
    int dcs_text_ok = !c || c->proto != DS_DCS || !strcmp(in.dcs_text, in.text.parts == 15 ? text : "");
    int ok = in.n > 0 && in.header_ok && in.header_first && names_ok && !in.header_changed && !in.seq_bad && !in.sync_bad &&
             in.last_ok && !in.after_last && !in.count_bad && timing_ok && dcs_text_ok;
    snprintf(last_check, sizeof last_check,
             "transmission %s to %s module %c over %s: %s; %d frames, header %s, names %s, header changed %d, numbers bad %d, "
             "syncs bad %d, counts bad %d, message '%s'%s, last frame %s, %.1f ms apart (%s)",
             my, ur, c ? c->refl_module : '?', c && c->proto == DS_DCS ? "DCS" : "DExtra", ok ? "GOOD" : "BAD", in.n,
             in.header_ok && in.header_first ? "good" : "wrong", names_ok ? "good" : "wrong", in.header_changed, in.seq_bad,
             in.sync_bad, in.count_bad, text, dcs_text_ok ? "" : " (DCS's differs)", in.last_ok ? "good" : "missing", gap, why);
    say("%s", last_check);
    if (c && c->refl_module == PARROT && in.nkeep > 0) {
        free(out.pkts);
        out.pkts = in.keep;
        in.keep = NULL;
        out.n = in.nkeep;
        out.at = 0;
        out.only = c;
        out.module = c->refl_module;
        out.proto = c->proto;
        out.next = now_us() + 1000000;
        out.active = 1;
        say("parrot: %d packets back to %s in a second", out.n, c->call);
    }
    free(in.keep);
    in.keep = NULL;
    in.nkeep = 0;
}

static void keep(const uint8_t *p, int n)
{
    if (in.keep && in.nkeep < MAXFRAMES && n <= 100) { in.keep[in.nkeep].len = n; memcpy(in.keep[in.nkeep].b, p, (size_t)n); in.nkeep++; }
}

static void check(struct client *from, const uint8_t *p, int n)
{
    struct ds_frame f;
    int r = ds_parse(from->proto, p, n, &f);
    if (r < 0) { crc_bad_total++; if (in.active && in.from == from) in.header_ok = 0; return; }
    if (r == 0) return;
    if (in.active && f.stream != in.stream) tx_end("another began");
    if (!in.active) {
        memset(&in, 0, sizeof in);
        in.active = 1;
        in.from = from;
        in.stream = f.stream;
        in.t0 = now_us();
        in.keep = malloc(sizeof(*in.keep) * MAXFRAMES);
        ds_slow_reset(&in.text);
        in.header_first = f.is_header;
        if (f.is_header) { in.h = f.header; in.header_ok = 1; }
        say("transmission from %s on module %c (stream %04x)", from->call, from->refl_module, f.stream);
    } else if (f.is_header && memcmp(&f.header, &in.h, sizeof in.h)) {
        in.header_changed++;
    }
    keep(p, n);
    if (!f.voice) return;
    in.t_last = now_us();
    if (in.last_ok) in.after_last++;
    if (in.n == 0) in.t0 = in.t_last;
    in.n++;
    if (f.seq != in.next_seq) in.seq_bad++;
    in.next_seq = (f.seq + 1) % DS_SUPER;
    if (from->proto == DS_DCS) {
        uint32_t count = (uint32_t)(p[58] | p[59] << 8 | p[60] << 16);
        if (in.n > 1 && count != in.next_count) in.count_bad++;
        in.next_count = count + 1;
        snprintf(in.dcs_text, sizeof in.dcs_text, "%s", f.text);
    }
    if (f.last) {
        in.last_ok = !memcmp(f.ambe, ds_end_ambe, DS_AMBE);
        tx_end("last frame");
        return;
    }
    if (f.seq == 0 && (f.slow[0] != 0x55 || f.slow[1] != 0x2D || f.slow[2] != 0x16)) in.sync_bad++;
    ds_slow_add(&in.text, f.seq, f.slow);
}

/* to every other client on the module, in its own protocol */
static void forward(struct client *from, const uint8_t *p, int n)
{
    struct ds_frame f;
    if (ds_parse(from->proto, p, n, &f) != 1) return;
    for (int i = 0; i < MAXC; i++) {
        struct client *c = &clients[i];
        if (!c->used || c == from || c->refl_module != from->refl_module) continue;
        if (c->proto == from->proto) { to(c, p, (size_t)n); continue; }
        uint8_t q[100];
        if (c->proto == DS_DCS) {
            if (!f.voice) continue;
            to(c, q, (size_t)ds_dcs_voice(q, f.stream, &in.h, f.seq, f.last, 0, f.ambe, f.slow, ""));
        } else {
            if (f.is_header && !f.voice) to(c, q, (size_t)ds_dextra_header(q, f.stream, &f.header));
            else to(c, q, (size_t)ds_dextra_voice(q, f.stream, f.seq, f.last, f.ambe, f.slow));
        }
    }
}

/* ---------- a call of its own ---------- */

static void make_call(const char *src, char module, double seconds, const char *text, char *reply, size_t rn)
{
    int frames = (int)(seconds * 50);
    if (frames < 1 || frames > MAXFRAMES - 2) { snprintf(reply, rn, "1 to %d seconds", (MAXFRAMES - 2) / 50); return; }
    free(out.pkts);
    out.pkts = malloc(sizeof(*out.pkts) * (size_t)(frames + 2));
    /* made in DExtra's packets; sent to a DCS client as DCS (play_tick) */
    struct ds_header h;
    memset(&h, 0, sizeof h);
    ds_field(h.rpt2, 8, NAME, module);
    ds_field(h.rpt1, 8, src, 'B');
    ds_field(h.ur, 8, "CQCQCQ", 0);
    ds_field(h.my, 8, src, 0);
    ds_field(h.sfx, 4, "TEST", 0);
    uint16_t stream = (uint16_t)(rand() % 0xFFFE + 1);
    int n = 0;
    out.pkts[n].len = ds_dextra_header(out.pkts[n].b, stream, &h);
    n++;
    for (int i = 0; i <= frames; i++) {
        uint8_t slow[DS_SLOW];
        ds_slow_put(i % DS_SUPER, text, slow);
        out.pkts[n].len = ds_dextra_voice(out.pkts[n].b, stream, i % DS_SUPER, i == frames, ds_ambe_silence, slow);
        n++;
    }
    out.n = n; out.at = 0; out.only = NULL; out.module = module; out.proto = DS_DEXTRA; out.next = now_us(); out.active = 1;
    snprintf(reply, rn, "calling: %d frames (%.1f s) from %s on module %c, message '%s'", frames, frames * 0.02, src, module, text);
    say("%s", reply);
}

static void play_tick(long long now)
{
    while (out.active && now >= out.next) {
        struct pkt *k = &out.pkts[out.at];
        struct ds_frame f;
        int voice = ds_parse(out.proto, k->b, k->len, &f) == 1 && f.voice;
        for (int i = 0; i < MAXC; i++) {
            struct client *c = &clients[i];
            if (!c->used || c->refl_module != out.module || (out.only && c != out.only)) continue;
            if (c->proto == out.proto) { to(c, k->b, (size_t)k->len); continue; }
            if (c->proto == DS_DCS && voice) {
                static struct ds_header h;
                uint8_t q[100];
                ds_parse(DS_DEXTRA, out.pkts[0].b, out.pkts[0].len, &f);
                h = f.header;
                ds_parse(out.proto, k->b, k->len, &f);
                to(c, q, (size_t)ds_dcs_voice(q, f.stream, &h, f.seq, f.last, (uint32_t)out.at, f.ambe, f.slow, ""));
            }
        }
        out.at++;
        if (voice) out.next += pace_us;   /* a header goes with the first frame */
        if (out.at >= out.n) { out.active = 0; say("played %d packets", out.n); }
    }
}

/* ---------- the protocol ---------- */

static void packet(enum ds_proto proto, const uint8_t *p, int n, const struct sockaddr_in *a)
{
    rx_pkts++;
    if (muted) return;
    struct client *c = find(proto, a);
    char call[16];
    int link = (proto == DS_DEXTRA && n == 11) || (proto == DS_DCS && n == 519);
    int unlink = (n == 11 || (proto == DS_DCS && n == 19)) && p[9] == ' ';
    if (link && !unlink) {
        ds_trim(call, (const char *)p, 8);
        uint8_t r[14];
        memcpy(r, p, 10);
        if (refuse || p[9] < 'A' || p[9] > 'Z') {
            memcpy(r + 10, "NAK", 4);
            sendto(proto == DS_DCS ? fdd : fdx, r, 14, 0, (const struct sockaddr *)a, sizeof *a);
            if (c) c->used = 0;
            say("refused %s on module %c", call, p[9]);
            return;
        }
        c = add(proto, a);
        if (!c) return;
        snprintf(c->call, sizeof c->call, "%s", call);
        c->module = (char)p[8];
        c->refl_module = (char)p[9];
        c->last = now_us();
        memcpy(r + 10, "ACK", 4);
        to(c, r, 14);
        say("linked %s (%c) on module %c over %s", call, c->module, c->refl_module, proto == DS_DCS ? "DCS" : "DExtra");
        return;
    }
    if (!c) return;
    c->last = now_us();
    if (unlink) {
        say("%s left", c->call);
        c->used = 0;
        return;
    }
    if ((proto == DS_DEXTRA && n == 9) || (proto == DS_DCS && n == 17)) return;   /* keepalive */
    check(c, p, n);
    if (c->refl_module != PARROT) forward(c, p, n);
}

static void keepalives(void)
{
    for (int i = 0; i < MAXC; i++) {
        struct client *c = &clients[i];
        if (!c->used) continue;
        uint8_t p[22];
        if (c->proto == DS_DEXTRA) {
            char f[9];
            ds_field(f, 8, NAME, 0);
            memcpy(p, f, 8);
            p[8] = 0;
            to(c, p, 9);
        } else {
            /* as xlxd: reflector, its module, a space, the client, its module twice, then a tag */
            char f[9];
            ds_field(f, 8, NAME, c->refl_module);
            memcpy(p, f, 8);
            p[8] = ' ';
            ds_field(f, 8, c->call, c->module);
            memcpy(p + 9, f, 8);
            p[17] = (uint8_t)c->module;
            p[18] = 0x0A; p[19] = 0; p[20] = 0x20; p[21] = 0x20;
            to(c, p, 22);
        }
    }
}

static void command(char *cmd, char *reply, size_t rn)
{
    char *argv[8];
    int argc = 0;
    for (char *t = strtok(cmd, " \t\r\n"); t && argc < 8; t = strtok(NULL, " \t\r\n")) argv[argc++] = t;
    if (!argc) { snprintf(reply, rn, "?"); return; }
    if (!strcmp(argv[0], "call") && argc >= 4) {
        char text[64] = "";
        for (int i = 4; i < argc; i++) { if (i > 4) strcat(text, " "); strncat(text, argv[i], sizeof text - strlen(text) - 2); }
        make_call(argv[1], argv[2][0], atof(argv[3]), text, reply, rn);
    } else if (!strcmp(argv[0], "refuse") && argc == 2) {
        refuse = !strcmp(argv[1], "on");
        snprintf(reply, rn, "refuse %s", refuse ? "on" : "off");
    } else if (!strcmp(argv[0], "pace") && argc == 2) {
        pace_us = atol(argv[1]);
        if (pace_us < 10000 || pace_us > 40000) pace_us = 20000;
        snprintf(reply, rn, "pace %ld us", pace_us);
    } else if (!strcmp(argv[0], "mute") && argc == 2) {
        muted = !strcmp(argv[1], "on");
        snprintf(reply, rn, "mute %s", muted ? "on" : "off");
    } else if (!strcmp(argv[0], "kick")) {
        int k = 0;
        for (int i = 0; i < MAXC; i++)
            if (clients[i].used) {
                uint8_t r[14];
                ds_dextra_link(r, clients[i].call, clients[i].module, clients[i].refl_module);
                memcpy(r + 10, "NAK", 4);   /* as xlxd answers one it no longer knows */
                to(&clients[i], r, 14);
                clients[i].used = 0;
                k++;
            }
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
    int xport = DS_DEXTRA_PORT, dport = DS_DCS_PORT, ctlport = 30099, i = 1, client = 0;
    if (argc > 1 && !strcmp(argv[1], "ctl")) { client = 1; i = 2; }
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-x") && i + 1 < argc) xport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) dport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) ctlport = atoi(argv[++i]);
        else { fprintf(stderr, "usage: dsrefl [-x DEXTRAPORT] [-d DCSPORT] [-c CTLPORT] | dsrefl ctl [-c CTLPORT] COMMAND\n"); return 2; }
    }
    if (client) return ctl_client(ctlport, argc - i, argv + i);
    srand((unsigned)time(NULL));
    fdx = bind_udp("0.0.0.0", xport);
    fdd = bind_udp("0.0.0.0", dport);
    ctl = bind_udp("127.0.0.1", ctlport);
    say("%s: DExtra on %d, DCS on %d, commands on 127.0.0.1:%d", NAME, xport, dport, ctlport);
    long long next_alive = now_us();
    for (;;) {
        struct pollfd p[3] = {{fdx, POLLIN, 0}, {fdd, POLLIN, 0}, {ctl, POLLIN, 0}};
        poll(p, 3, out.active ? 2 : 100);
        long long now = now_us();
        for (int k = 0; k < 2; k++) {
            if (!(p[k].revents & POLLIN)) continue;
            uint8_t b[1024];
            struct sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t r = recvfrom(k ? fdd : fdx, b, sizeof b, 0, (struct sockaddr *)&a, &al);
            if (r > 0) packet(k ? DS_DCS : DS_DEXTRA, b, (int)r, &a);
        }
        if (p[2].revents & POLLIN) {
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
        if (in.active && now - in.t_last > 1500000 && now - in.t0 > 1500000) tx_end("no last frame: timed out");
        play_tick(now);
        if (now >= next_alive) { keepalives(); next_alive = now + 5000000; }
        for (int k = 0; k < MAXC; k++)
            if (clients[k].used && now - clients[k].last > 60000000) {
                say("%s timed out", clients[k].call);
                clients[k].used = 0;
            }
    }
}
