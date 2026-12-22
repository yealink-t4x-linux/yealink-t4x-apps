// SPDX-License-Identifier: AGPL-3.0-or-later
/* dmrmaster: a small DMR master for testing the RadioHead app, never for use on a
 * real network. It speaks the homebrew protocol (../homebrew.h) on UDP.
 *
 *   dmrmaster [-p PORT] [-w PASSWORD] [-c CTLPORT]    run the master
 *   dmrmaster ctl [-c CTLPORT] COMMAND...             send it a command, print the answer
 *
 * What it does:
 *   - logs clients in (any id, the one password), answers pings
 *   - checks each call a client sends: the header's LC against the DMRD
 *     header, the sync and EMB of each voice burst, the embedded LC, and the
 *     terminator; it says what it found, one line per call
 *   - talkgroup 9990 is a parrot: a call to it is played back to the caller
 *     a second after it ends
 *   - other calls go to every other client
 *
 * Commands, on 127.0.0.1 CTLPORT (default 62099):
 *   call SRC DST SLOT group|private FILE    play FILE (9-byte AMBE frames) to every client
 *   refuse on|off       refuse logins (MSTNAK)
 *   mute on|off         stop answering anything, as if the master had gone
 *   kick                MSTCL to every client
 *   pace US            send a call's bursts US microseconds apart (60000, real time): a slow or fast sender
 *   stats               clients, packets, the last call checked
 * Every line it prints starts with "dmrmaster:" and goes to stdout. */
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../dmr.h"
#include "../homebrew.h"
#include "../sha256.h"

#define MAXC 8
#define MAXFRAMES 6000            /* bursts kept for the parrot: 6 minutes */
#define PARROT_TG 9990

struct client {
    int used, state;              /* 1 salt sent, 2 authenticated, 3 linked */
    uint32_t id;
    struct sockaddr_in addr;
    uint8_t salt[4];
    long long last;
    char callsign[9];
};

/* a call coming in, being checked and perhaps kept */
struct incall {
    int active;
    uint32_t stream, src, dst;
    int slot, priv;
    int header_ok, header_bad, bursts, sync_bad, emb_bad, emb_lc_ok, emb_lc_bad, term_ok, order_bad;
    int next_place;
    struct dmr_emb_rx emb;
    long long last;
    struct client *from;
    int n;                        /* packets kept for the parrot */
    uint8_t (*keep)[HB_DMRD_LEN];
};

/* a call being played out */
struct outcall {
    int active;
    uint8_t (*pkts)[HB_DMRD_LEN];
    int n, at;
    long long next;
    struct client *only;          /* NULL: every client */
};

static struct client clients[MAXC];
static struct incall in;
static struct outcall out;
static int fd, ctl, refuse, muted;
static const char *password = "passw0rd";
static unsigned long rx_pkts, tx_pkts;
static long pace_us = 60000;   /* between bursts played: 60 ms is real time; a network's sender may be off it */
static char last_check[256] = "none";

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
    printf("dmrmaster: ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static void to(struct client *c, const void *p, size_t n)
{
    sendto(fd, p, n, 0, (struct sockaddr *)&c->addr, sizeof c->addr);
    tx_pkts++;
}

static void to_id(struct client *c, const char *tag, uint32_t id)
{
    uint8_t p[16];
    size_t l = strlen(tag);
    memcpy(p, tag, l);
    hb_put32(p + l, id);
    to(c, p, l + 4);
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

/* ---------- checking a call ---------- */

static void call_end(const char *why)
{
    if (!in.active) return;
    in.active = 0;
    int ok = in.header_ok && !in.header_bad && !in.sync_bad && !in.emb_bad && in.emb_lc_ok && !in.emb_lc_bad && in.term_ok &&
             !in.order_bad && in.bursts > 0;
    snprintf(last_check, sizeof last_check,
             "call %u to %s%u slot %d: %s; header %s, %d bursts, sync bad %d, EMB bad %d, embedded LC %d good %d bad, "
             "terminator %s, out of order %d (%s)",
             in.src, in.priv ? "private " : "TG ", in.dst, in.slot, ok ? "GOOD" : "BAD", in.header_ok ? "good" : "missing",
             in.bursts, in.sync_bad, in.emb_bad, in.emb_lc_ok, in.emb_lc_bad, in.term_ok ? "good" : "missing", in.order_bad, why);
    say("%s", last_check);
    if (!in.priv && in.dst == PARROT_TG && in.n > 0 && in.from) {
        /* play it back to the caller, as a new stream, a second from now */
        free(out.pkts);
        out.pkts = in.keep;
        in.keep = NULL;
        out.n = in.n;
        out.at = 0;
        out.only = in.from;
        out.next = now_us() + 1000000;
        out.active = 1;
        uint32_t stream = (uint32_t)rand();
        for (int i = 0; i < out.n; i++) hb_put32(out.pkts[i] + 16, stream);
        say("parrot: %d packets back to %u in a second", out.n, in.from->id);
    }
    free(in.keep);
    in.keep = NULL;
    in.n = 0;
}

static void check(struct client *from, const uint8_t *p, int n)
{
    struct hb_dmrd d;
    if (hb_dmrd_unpack(p, n, &d) < 0) return;
    if (!in.active || d.stream != in.stream) {
        if (in.active) call_end("a new stream began");
        memset(&in, 0, sizeof in);
        in.active = 1;
        in.stream = d.stream; in.src = d.src; in.dst = d.dst; in.slot = d.slot; in.priv = d.priv;
        in.from = from;
        in.keep = malloc(sizeof(*in.keep) * MAXFRAMES);
        say("call %u to %s%u slot %d from %s (stream %08x)", d.src, d.priv ? "private " : "TG ", d.dst, d.slot, from->callsign,
            d.stream);
    }
    in.last = now_us();
    if (in.keep && in.n < MAXFRAMES) memcpy(in.keep[in.n++], p, HB_DMRD_LEN);
    int cc, dt, pi, lcss;
    struct dmr_lc lc;
    if (d.ftype == HB_FT_DATA_SYNC) {
        int st = dmr_get_slot_type(d.burst, &cc, &dt);
        if (dmr_get_sync(d.burst) != DMR_SYNC_BS_DATA && dmr_get_sync(d.burst) != DMR_SYNC_MS_DATA) in.sync_bad++;
        if (d.dtype == DMR_DT_VOICE_HEADER) {
            if (st == 0 && dt == DMR_DT_VOICE_HEADER && dmr_read_lc_burst(d.burst, dt, &lc) == 0 && lc.src == d.src &&
                lc.dst == d.dst && lc.flco == (d.priv ? DMR_FLCO_PRIVATE : DMR_FLCO_GROUP))
                in.header_ok++;
            else
                in.header_bad++;
        } else if (d.dtype == DMR_DT_TERMINATOR) {
            if (st == 0 && dt == DMR_DT_TERMINATOR && dmr_read_lc_burst(d.burst, dt, &lc) == 0 && lc.src == d.src && lc.dst == d.dst)
                in.term_ok = 1;
            call_end("terminator");
        }
        return;
    }
    in.bursts++;
    if (d.dtype != in.next_place) in.order_bad++;
    in.next_place = (d.dtype + 1) % 6;
    if (d.ftype == HB_FT_VOICE_SYNC) {
        if (d.dtype != 0 || (dmr_get_sync(d.burst) != DMR_SYNC_BS_VOICE && dmr_get_sync(d.burst) != DMR_SYNC_MS_VOICE)) in.sync_bad++;
        return;
    }
    if (dmr_get_emb(d.burst, &cc, &pi, &lcss) < 0) { in.emb_bad++; return; }
    static const int want[6] = {-1, DMR_LCSS_FIRST, DMR_LCSS_CONT, DMR_LCSS_CONT, DMR_LCSS_LAST, DMR_LCSS_SINGLE};
    if (d.dtype < 1 || d.dtype > 5 || lcss != want[d.dtype]) in.emb_bad++;
    if (dmr_embedded_add(&in.emb, d.burst, lcss, &lc)) {
        if (lc.src == d.src && lc.dst == d.dst) in.emb_lc_ok++;
        else in.emb_lc_bad++;
    }
}

/* ---------- playing a call from a file ---------- */

static void play_file(uint32_t src, uint32_t dst, int slot, int priv, const char *path, char *reply, size_t rn)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(reply, rn, "cannot open %s", path); return; }
    static uint8_t frames[MAXFRAMES * 3][DMR_AMBE];
    int nf = 0;
    while (nf < MAXFRAMES * 3 && fread(frames[nf], DMR_AMBE, 1, f) == 1) nf++;
    fclose(f);
    while (nf % 3) memcpy(frames[nf++], dmr_ambe_silence, DMR_AMBE);
    int bursts = nf / 3, n = 0;
    free(out.pkts);
    out.pkts = malloc(sizeof(*out.pkts) * (size_t)(bursts + 2));
    struct hb_dmrd d;
    memset(&d, 0, sizeof d);
    d.src = src; d.dst = dst; d.slot = slot; d.priv = priv; d.stream = (uint32_t)rand(); d.repeater = 1;
    struct dmr_lc lc = {priv ? DMR_FLCO_PRIVATE : DMR_FLCO_GROUP, 0, 0, dst, src};
    uint8_t frag[4][4];
    dmr_embedded_lc(&lc, frag);
    d.ftype = HB_FT_DATA_SYNC; d.dtype = DMR_DT_VOICE_HEADER;
    dmr_make_lc_burst(d.burst, &lc, DMR_DT_VOICE_HEADER, 1);
    d.seq = (uint8_t)n; hb_dmrd_pack(&d, out.pkts[n++]);
    for (int b = 0; b < bursts; b++) {
        int place = b % 6;
        dmr_make_voice(d.burst, place, (const uint8_t (*)[DMR_AMBE])frames[3 * b], frag, 1);
        d.ftype = place == 0 ? HB_FT_VOICE_SYNC : HB_FT_VOICE;
        d.dtype = place;
        d.seq = (uint8_t)n; hb_dmrd_pack(&d, out.pkts[n++]);
    }
    d.ftype = HB_FT_DATA_SYNC; d.dtype = DMR_DT_TERMINATOR;
    dmr_make_lc_burst(d.burst, &lc, DMR_DT_TERMINATOR, 1);
    d.seq = (uint8_t)n; hb_dmrd_pack(&d, out.pkts[n++]);
    out.n = n; out.at = 0; out.only = NULL; out.next = now_us(); out.active = 1;
    snprintf(reply, rn, "playing %d bursts (%.1f s) from %u to %s%u slot %d", bursts, bursts * 0.06, src, priv ? "private " : "TG ",
             dst, slot);
    say("%s", reply);
}

static void play_tick(long long now)
{
    while (out.active && now >= out.next) {
        for (int i = 0; i < MAXC; i++) {
            struct client *c = &clients[i];
            if (!c->used || c->state != 3 || (out.only && c != out.only)) continue;
            to(c, out.pkts[out.at], HB_DMRD_LEN);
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
    if (hb_is(p, n, "RPTL") && n >= 8) {
        c = add(a);
        if (!c) return;
        c->id = hb_get32(p + 4);
        if (refuse) { to_id(c, "MSTNAK", c->id); c->used = 0; say("refused %u", c->id); return; }
        for (int i = 0; i < 4; i++) c->salt[i] = (uint8_t)rand();
        uint8_t r[10];
        memcpy(r, "RPTACK", 6);
        memcpy(r + 6, c->salt, 4);
        to(c, r, sizeof r);
        c->state = 1;
        say("login from %u", c->id);
        return;
    }
    if (!c) {
        if (n >= 8 && (hb_is(p, n, "RPTPING") || hb_is(p, n, "DMRD") || hb_is(p, n, "RPTK") || hb_is(p, n, "RPTC"))) {
            struct client tmp; tmp.addr = *a;
            to_id(&tmp, "MSTNAK", 0);
        }
        return;
    }
    c->last = now_us();
    if (hb_is(p, n, "RPTK") && n >= 40 && c->state == 1) {
        uint8_t buf[4 + 64], want[32];
        size_t pl = strlen(password);
        memcpy(buf, c->salt, 4);
        memcpy(buf + 4, password, pl);
        sha256(buf, 4 + pl, want);
        if (memcmp(want, p + 8, 32)) { to_id(c, "MSTNAK", c->id); say("wrong password from %u", c->id); c->used = 0; return; }
        c->state = 2;
        to_id(c, "RPTACK", c->id);
    } else if (hb_is(p, n, "RPTCL")) {
        say("%u (%s) left", c->id, c->callsign);
        c->used = 0;
    } else if (hb_is(p, n, "RPTC") && n >= HB_CONFIG_LEN && c->state == 2) {
        memcpy(c->callsign, p + 8, 8);
        c->callsign[8] = 0;
        for (int i = 7; i >= 0 && c->callsign[i] == ' '; i--) c->callsign[i] = 0;
        c->state = 3;
        to_id(c, "RPTACK", c->id);
        say("linked %u (%s)", c->id, c->callsign);
    } else if (hb_is(p, n, "RPTO") && c->state == 3) {
        say("options from %u: %.*s", c->id, n - 8, p + 8);
        to_id(c, "RPTACK", c->id);
    } else if (hb_is(p, n, "RPTPING")) {
        if (c->state == 3) to_id(c, "MSTPONG", c->id);
        else to_id(c, "MSTNAK", c->id);
    } else if (hb_is(p, n, "DMRD") && n >= 53) {
        if (c->state != 3) { to_id(c, "MSTNAK", c->id); return; }
        check(c, p, n);
        struct hb_dmrd d;
        if (hb_dmrd_unpack(p, n, &d) < 0 || (!d.priv && d.dst == PARROT_TG)) return;
        for (int i = 0; i < MAXC; i++)
            if (clients[i].used && clients[i].state == 3 && &clients[i] != c) to(&clients[i], p, (size_t)n);
    }
}

static void command(char *cmd, char *reply, size_t rn)
{
    char *argv[8];
    int argc = 0;
    for (char *t = strtok(cmd, " \t\r\n"); t && argc < 8; t = strtok(NULL, " \t\r\n")) argv[argc++] = t;
    if (!argc) { snprintf(reply, rn, "?"); return; }
    if (!strcmp(argv[0], "call") && argc == 6) {
        play_file((uint32_t)strtoul(argv[1], NULL, 10), (uint32_t)strtoul(argv[2], NULL, 10), atoi(argv[3]),
                  !strcmp(argv[4], "private"), argv[5], reply, rn);
    } else if (!strcmp(argv[0], "refuse") && argc == 2) {
        refuse = !strcmp(argv[1], "on");
        snprintf(reply, rn, "refuse %s", refuse ? "on" : "off");
    } else if (!strcmp(argv[0], "mute") && argc == 2) {
        muted = !strcmp(argv[1], "on");
        snprintf(reply, rn, "mute %s", muted ? "on" : "off");
    } else if (!strcmp(argv[0], "pace") && argc == 2) {
        pace_us = atol(argv[1]);
        if (pace_us < 20000 || pace_us > 120000) pace_us = 60000;
        snprintf(reply, rn, "pace %ld us", pace_us);
    } else if (!strcmp(argv[0], "kick")) {
        int k = 0;
        for (int i = 0; i < MAXC; i++)
            if (clients[i].used) { to_id(&clients[i], "MSTCL", clients[i].id); clients[i].used = 0; k++; }
        snprintf(reply, rn, "kicked %d", k);
    } else if (!strcmp(argv[0], "stats")) {
        int k = 0;
        for (int i = 0; i < MAXC; i++) k += clients[i].used && clients[i].state == 3;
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
    char msg[512] = "", reply[600];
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
    if (poll(&p, 1, 2000) <= 0) { fprintf(stderr, "no answer\n"); return 1; }
    ssize_t r = recv(s, reply, sizeof reply - 1, 0);
    if (r < 0) return 1;
    reply[r] = 0;
    printf("%s\n", reply);
    return 0;
}

int main(int argc, char **argv)
{
    int port = HB_PORT, ctlport = 62099, i = 1, client = 0;
    if (argc > 1 && !strcmp(argv[1], "ctl")) { client = 1; i = 2; }
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-w") && i + 1 < argc) password = argv[++i];
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) ctlport = atoi(argv[++i]);
        else { fprintf(stderr, "usage: dmrmaster [-p PORT] [-w PASSWORD] [-c CTLPORT] | dmrmaster ctl [-c CTLPORT] COMMAND\n"); return 2; }
    }
    if (client) return ctl_client(ctlport, argc - i, argv + i);
    srand((unsigned)time(NULL));
    fd = bind_udp("0.0.0.0", port);
    ctl = bind_udp("127.0.0.1", ctlport);
    say("listening on %d, commands on 127.0.0.1:%d", port, ctlport);
    for (;;) {
        struct pollfd p[2] = {{fd, POLLIN, 0}, {ctl, POLLIN, 0}};
        int wait = out.active ? 5 : 100;
        poll(p, 2, wait);
        long long now = now_us();
        if (p[0].revents & POLLIN) {
            uint8_t b[1024];
            struct sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t r = recvfrom(fd, b, sizeof b, 0, (struct sockaddr *)&a, &al);
            if (r > 0) packet(b, (int)r, &a);
        }
        if (p[1].revents & POLLIN) {
            char b[512], reply[600];
            struct sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t r = recvfrom(ctl, b, sizeof b - 1, 0, (struct sockaddr *)&a, &al);
            if (r > 0) {
                b[r] = 0;
                command(b, reply, sizeof reply);
                sendto(ctl, reply, strlen(reply), 0, (struct sockaddr *)&a, al);
            }
        }
        if (in.active && now - in.last > 1500000) call_end("no terminator: timed out");
        play_tick(now);
        for (int k = 0; k < MAXC; k++)
            if (clients[k].used && clients[k].state == 3 && now - clients[k].last > 60000000) {
                say("%u timed out", clients[k].id);
                clients[k].used = 0;
            }
    }
}
