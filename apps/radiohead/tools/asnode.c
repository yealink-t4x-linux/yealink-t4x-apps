// SPDX-License-Identifier: AGPL-3.0-or-later
/* asnode: a small AllStarLink node and App Authentication API for testing the
 * RadioHead app, never for use on the real network. Its wire format is written
 * out here byte by byte, apart from ../allstar.c, so the two agree only if both
 * follow IAX2 (RFC 5456), as the owner's esp32-allstar fake node does.
 *
 *   asnode [-p IAXPORT] [-t APIPORT] [-c CTLPORT] [-w PORTALPASSWORD] [-s IAXSECRET]
 *   asnode ctl [-c CTLPORT] COMMAND...      send it a command, print the answer
 *
 * The API, HTTP on APIPORT: POST /v1/appauth/request with the callsign,
 * PORTALPASSWORD (default passw0rd) and a client-id gives a one-time token
 * ({"status":true,"auth-token":...}), or {"status":false} for the wrong one.
 *
 * The node, IAX2 on UDP IAXPORT (default 4569), node 2001: a NEW without a
 * call token gets one (CALLTOKEN); with it, a calling name TOKEN/CALLSIGN with
 * a token the API gave (used once) is accepted, or with -s an MD5 login to
 * the user's secret; anything else is refused (REJECT). Then ACCEPT (ulaw),
 * ANSWER and "!NEWKEY1!", which the station must answer. It answers PING and
 * LAGRQ, acknowledges each reliable frame, and checks each transmission: keyed
 * first (RADIO_KEY), ulaw voice frames of 160 bytes 20 ms apart by their
 * timestamps, at least half of them not silent, then RADIO_UNKEY. One line
 * says what it found, and what was said is played back a second later, as a
 * parrot does.
 *
 * Commands, on 127.0.0.1 CTLPORT (default 4599):
 *   call FILE      FILE (8000 Hz 16-bit speech) as ulaw, keyed, to the station
 *   text TEXT      a text frame to the station
 *   hangup         HANGUP to the station
 *   stats          tokens, the call, frames, the last transmission checked
 * Every line it prints starts with "asnode:" and goes to stdout. */
#include <arpa/inet.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../md5.h"

#define NODE "2001"
#define MAXF 4500                 /* frames kept for the parrot: 90 s */

static int udp, api, ctl;
static char portal_pw[64] = "passw0rd", iax_secret[64] = "";
static char tokens[8][65];
static int ntokens;
static char last_check[300] = "none";
static unsigned long rx_frames, tx_frames;
static long pace_us = 20000;   /* between frames played: 20 ms is real time; a sender may be off it ("pace US") */

/* the call */
static struct {
    int up, accepted;
    struct sockaddr_in peer;
    uint16_t ccall, ncall;
    uint8_t oseq, iseq;
    long long t0;
    char who[64];
    int newkey_answered;
    char challenge[16];
} call;

/* a transmission coming in */
static struct {
    int keyed, n, loud, bad, gaps, voiced_before_key;
    uint32_t last_ts;
    uint8_t (*keep)[160];
} in;

/* frames going out */
static struct {
    int active, n, at, keyed;
    long long next;
    uint8_t (*f)[160];
} out;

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
    printf("asnode: ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

/* ---------- G.711 mu-law, written out apart from ../allstar.c ---------- */

static int16_t unulaw(uint8_t u)
{
    u = (uint8_t)~u;
    int sign = u & 0x80, exp = (u >> 4) & 7, mant = u & 15;
    int v = ((mant << 3) + 0x84) << exp;
    return (int16_t)(sign ? 0x84 - v : v - 0x84);
}

static uint8_t ulaw(int16_t s)
{
    int sign = s < 0 ? 0x80 : 0, v = s < 0 ? -(int)s : s;
    if (v > 32635) v = 32635;
    v += 0x84;
    int exp = 7;
    for (int m = 0x4000; !(v & m) && exp > 0; m >>= 1) exp--;
    int mant = (v >> (exp + 3)) & 15;
    return (uint8_t)~(sign | exp << 4 | mant);
}

/* ---------- IAX2, the node's side ---------- */

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static unsigned get16(const uint8_t *p) { return (unsigned)(p[0] << 8 | p[1]); }

static uint32_t ts_now(void) { return (uint32_t)((now_us() - call.t0) / 1000); }

static void to_station(const uint8_t *f, int n)
{
    sendto(udp, f, (size_t)n, 0, (struct sockaddr *)&call.peer, sizeof call.peer);
    tx_frames++;
}

/* a full frame: reliable ones take the next sequence number */
static void full(int type, int sub, uint32_t ts, const uint8_t *p, int n, int reliable)
{
    uint8_t f[600];
    put16(f, 0x8000 | call.ncall);
    put16(f + 2, call.ccall);
    f[4] = (uint8_t)(ts >> 24); f[5] = (uint8_t)(ts >> 16); f[6] = (uint8_t)(ts >> 8); f[7] = (uint8_t)ts;
    f[8] = call.oseq;
    f[9] = call.iseq;
    f[10] = (uint8_t)type;
    f[11] = (uint8_t)sub;
    if (n) memcpy(f + 12, p, (size_t)n);
    if (reliable) call.oseq++;
    to_station(f, 12 + n);
}

static void ie(uint8_t *b, int *n, int type, const void *d, int len)
{
    b[(*n)++] = (uint8_t)type;
    b[(*n)++] = (uint8_t)len;
    memcpy(b + *n, d, (size_t)len);
    *n += len;
}

/* an element of a NEW or AUTHREP, as text */
static int ie_get(const uint8_t *p, int n, int type, char *out, int on)
{
    int found = 0;
    for (int i = 0; i + 2 <= n && i + 2 + p[i + 1] <= n; i += 2 + p[i + 1])
        if (p[i] == type) { snprintf(out, (size_t)on, "%.*s", p[i + 1], (const char *)p + i + 2); found = 1; }
    return found;
}

static int token_ok(const char *t)
{
    for (int i = 0; i < ntokens; i++)
        if (!strcmp(tokens[i], t)) { memmove(tokens[i], tokens[i + 1], sizeof tokens[0] * (size_t)(ntokens - i - 1)); ntokens--; return 1; }
    return 0;
}

static void accept_call(void)
{
    uint8_t b[64];
    int n = 0;
    uint8_t fmt[4] = {0, 0, 0, 4};   /* ulaw */
    ie(b, &n, 9, fmt, 4);
    full(6, 7, ts_now(), b, n, 1);           /* ACCEPT */
    full(4, 4, ts_now(), NULL, 0, 1);        /* ANSWER */
    full(7, 0, ts_now(), (const uint8_t *)"!NEWKEY1!", 9, 1);
    call.accepted = 1;
    say("call from %s accepted", call.who);
}

static void refuse(const char *why)
{
    uint8_t b[96];
    int n = 0;
    ie(b, &n, 22, why, (int)strlen(why));
    full(6, 6, ts_now(), b, n, 1);           /* REJECT */
    say("call refused: %s", why);
    call.up = 0;
}

static void in_end(void)
{
    int good = in.n >= 10 && !in.bad && !in.gaps && !in.voiced_before_key && in.loud * 2 >= in.n;
    snprintf(last_check, sizeof last_check,
             "transmission from %s: %s; %d frames, timestamp gaps %d, bad frames %d, voice before RADIO_KEY %d, speech in %d",
             call.who, good ? "GOOD" : "BAD", in.n, in.gaps, in.bad, in.voiced_before_key, in.loud);
    say("%s", last_check);
    if (in.n) {
        /* the parrot: played back a second later */
        free(out.f);
        out.f = in.keep;
        in.keep = NULL;
        out.n = in.n;
        out.at = 0;
        out.active = 1;
        out.keyed = 0;
        out.next = now_us() + 1000000;
    }
    free(in.keep);
    memset(&in, 0, sizeof in);
}

static void voice(const uint8_t *p, int n, uint32_t ts, int is_full)
{
    if (!in.keyed) { in.voiced_before_key++; return; }
    if (!in.keep) in.keep = malloc(sizeof *in.keep * MAXF);
    if (n != 160) in.bad++;
    if (in.n && ts != in.last_ts + 20 && !is_full) in.gaps++;
    in.last_ts = ts;
    long long e = 0;
    for (int i = 0; i < n; i++) { int s = unulaw(p[i]); e += (long long)s * s; }
    if (n && e / n > 100 * 100) in.loud++;
    if (in.keep && in.n < MAXF && n == 160) memcpy(in.keep[in.n], p, 160);
    in.n++;
}

static void from_station(const uint8_t *d, int n, const struct sockaddr_in *a)
{
    rx_frames++;
    if (n < 4) return;
    if (!(d[0] & 0x80)) {
        /* a mini frame: voice */
        if (!call.accepted || (get16(d) & 0x7FFF) != call.ccall) return;
        uint32_t ts = (in.last_ts & 0xFFFF0000u) | get16(d + 2);
        voice(d + 4, n - 4, ts, 0);
        return;
    }
    if (n < 12) return;
    unsigned src = get16(d) & 0x7FFF;
    uint32_t ts = (uint32_t)d[4] << 24 | (uint32_t)d[5] << 16 | (uint32_t)d[6] << 8 | d[7];
    int oseq = d[8], type = d[10], sub = d[11];
    const uint8_t *p = d + 12;
    int pl = n - 12;
    if (type == 6 && sub == 1) {   /* NEW */
        char tok[64] = "", name[160] = "", num[32] = "", user[64] = "";
        int has_tok = 0;
        for (int i = 0; i + 2 <= pl && i + 2 + p[i + 1] <= pl; i += 2 + p[i + 1])
            if (p[i] == 54) { has_tok = 1; snprintf(tok, sizeof tok, "%.*s", p[i + 1], (const char *)p + i + 2); }
        if (!tok[0]) {
            /* a call token first: sent with no call of our own */
            uint8_t f[64];
            int k = 0;
            put16(f, 0x8000 | 0);
            put16(f + 2, src);
            memset(f + 4, 0, 6);
            f[10] = 6; f[11] = 40;
            k = 12;
            ie(f, &k, 54, "T48TESTTOKEN", 12);
            sendto(udp, f, (size_t)k, 0, (const struct sockaddr *)a, sizeof *a);
            tx_frames++;
            say("call token sent%s", has_tok ? "" : " (NEW without one)");
            return;
        }
        memset(&call, 0, sizeof call);
        call.up = 1;
        call.peer = *a;
        call.ccall = (uint16_t)src;
        call.ncall = (uint16_t)(0x100 + rand() % 0x7000);
        call.t0 = now_us();
        call.iseq = (uint8_t)(oseq + 1);
        full(6, 4, ts, NULL, 0, 0);   /* ACK */
        ie_get(p, pl, 4, name, sizeof name);
        ie_get(p, pl, 2, num, sizeof num);
        ie_get(p, pl, 6, user, sizeof user);
        snprintf(call.who, sizeof call.who, "%s", name);
        say("NEW: user %s, calling name %s, calling number %s", user, name, num);
        if (strcmp(num, NODE)) { refuse("No such node"); return; }
        if (iax_secret[0]) {
            /* a fixed user: MD5 */
            uint8_t b[64];
            int k = 0;
            uint8_t methods[2] = {0, 2};
            snprintf(call.challenge, sizeof call.challenge, "%08d", rand() % 100000000);
            ie(b, &k, 14, methods, 2);
            ie(b, &k, 15, call.challenge, (int)strlen(call.challenge));
            ie(b, &k, 6, user, (int)strlen(user));
            full(6, 8, ts_now(), b, k, 1);   /* AUTHREQ */
            return;
        }
        char *slash = strchr(name, '/');
        if (!slash) { refuse("No token"); return; }
        *slash = 0;
        snprintf(call.who, sizeof call.who, "%s", slash + 1);
        if (!token_ok(name)) { refuse("Bad token"); return; }
        accept_call();
        return;
    }
    if (!call.up || src != call.ccall) return;
    if (type == 6 && sub == 4) return;   /* their ACK */
    if (oseq != call.iseq) { full(6, 4, ts, NULL, 0, 0); return; }   /* sent again: acknowledged again */
    call.iseq++;
    full(6, 4, ts, NULL, 0, 0);   /* ACK */
    if (type == 6 && sub == 9) {   /* AUTHREP */
        char got[64] = "", s[128], want[33];
        uint8_t dg[16];
        ie_get(p, pl, 16, got, sizeof got);
        int l = snprintf(s, sizeof s, "%s%s", call.challenge, iax_secret);
        md5(s, (size_t)l, dg);
        for (int i = 0; i < 16; i++) snprintf(want + 2 * i, 3, "%02x", dg[i]);
        if (strcmp(got, want)) refuse("Bad secret");
        else accept_call();
    } else if (type == 6 && (sub == 2 || sub == 11)) {   /* PING, LAGRQ */
        full(6, sub == 2 ? 3 : 12, ts, NULL, 0, 1);
    } else if (type == 6 && sub == 5) {   /* HANGUP */
        say("%s hung up", call.who);
        if (in.keyed) in_end();
        call.up = 0;
    } else if (type == 4 && (sub == 12 || sub == 13)) {
        if (sub == 12) { in.keyed = 1; say("%s keyed", call.who); }
        else if (in.keyed) in_end();
    } else if (type == 7) {
        say("text from %s: %.*s", call.who, pl, (const char *)p);
        if (pl >= 9 && !memcmp(p, "!NEWKEY1!", 9)) call.newkey_answered = 1;
    } else if (type == 2) {
        in.last_ts = ts;
        voice(p, pl, ts, 1);
    }
}

static void play_tick(long long now)
{
    while (out.active && call.up && call.accepted && now >= out.next) {
        if (!out.keyed) { full(4, 12, ts_now(), NULL, 0, 1); out.keyed = 1; }   /* RADIO_KEY */
        uint32_t ts = ts_now() & ~1u;
        if (out.at == 0 || (out.at % 200) == 0) {
            full(2, 0x82, ts, out.f[out.at], 160, 1);   /* a full voice frame now and then: ulaw is 1 << 2 */
        } else {
            uint8_t f[164];
            put16(f, call.ncall);
            put16(f + 2, ts & 0xFFFF);
            memcpy(f + 4, out.f[out.at], 160);
            to_station(f, 164);
        }
        out.next += pace_us;
        if (++out.at >= out.n) {
            full(4, 13, ts_now(), NULL, 0, 1);   /* RADIO_UNKEY */
            out.active = 0;
            say("played %d frames", out.n);
        }
    }
}

/* ---------- the API ---------- */

static void api_serve(int fd)
{
    char b[4096];
    int n = 0;
    struct pollfd p = {fd, POLLIN, 0};
    while (n < (int)sizeof b - 1 && poll(&p, 1, 2000) > 0) {
        ssize_t r = recv(fd, b + n, sizeof b - 1 - (size_t)n, 0);
        if (r <= 0) break;
        n += (int)r;
        b[n] = 0;
        char *he = strstr(b, "\r\n\r\n");
        const char *cl = strstr(b, "Content-Length: ");
        if (he && cl && n - (int)(he + 4 - b) >= atoi(cl + 16)) break;
    }
    b[n] = 0;
    char reply[512], body[256], user[80] = "", pass[80] = "", cid[80] = "";
    char *bd = strstr(b, "\r\n\r\n");
    const char *u = bd ? strstr(bd, "\"username\":\"") : NULL, *pw = bd ? strstr(bd, "\"password\":\"") : NULL,
               *ci = bd ? strstr(bd, "\"client-id\":\"") : NULL;
    if (u) snprintf(user, sizeof user, "%.*s", (int)strcspn(u + 12, "\""), u + 12);
    if (pw) snprintf(pass, sizeof pass, "%.*s", (int)strcspn(pw + 12, "\""), pw + 12);
    if (ci) snprintf(cid, sizeof cid, "%.*s", (int)strcspn(ci + 13, "\""), ci + 13);
    int ok = strncmp(b, "POST /v1/appauth/request ", 25) == 0 && user[0] && !strcmp(pass, portal_pw) && strlen(cid) == 36;
    if (ok && ntokens < 8) {
        uint8_t d[32];
        char seed[64];
        snprintf(seed, sizeof seed, "%s%d", user, rand());
        md5(seed, strlen(seed), d);
        md5(d, 16, d + 16);
        for (int i = 0; i < 32; i++) snprintf(tokens[ntokens] + 2 * i, 3, "%02x", d[i]);
        snprintf(body, sizeof body, "{\"status\":true,\"auth-token\":\"%s\"}", tokens[ntokens]);
        ntokens++;
    } else {
        snprintf(body, sizeof body, "{\"status\":false,\"error\":\"bad credentials\"}");
    }
    say("token request from %s, client %s: %s", user, cid, ok ? "token given" : "refused");
    /* chunked, as a server may send it */
    int k = snprintf(reply, sizeof reply, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n%x\r\n%s\r\n0\r\n\r\n",
                     (unsigned)strlen(body), body);
    ssize_t w = send(fd, reply, (size_t)k, MSG_NOSIGNAL);
    (void)w;
    close(fd);
}

/* ---------- commands ---------- */

static void command(char *cmd, char *reply, size_t rn)
{
    cmd[strcspn(cmd, "\n")] = 0;
    char *arg = strchr(cmd, ' ');
    if (arg) *arg++ = 0;
    if (!strcmp(cmd, "call") && arg) {
        FILE *f = fopen(arg, "rb");
        if (!f) { snprintf(reply, rn, "cannot read %s", arg); return; }
        free(out.f);
        out.f = malloc(sizeof *out.f * MAXF);
        int16_t pcm[160];
        int n = 0;
        while (n < MAXF && fread(pcm, sizeof pcm, 1, f) == 1) {
            for (int i = 0; i < 160; i++) out.f[n][i] = ulaw(pcm[i]);
            n++;
        }
        fclose(f);
        out.n = n;
        out.at = 0;
        out.keyed = 0;
        out.active = n > 0;
        out.next = now_us();
        snprintf(reply, rn, "playing %d frames (%.1f s) to %s", n, n * 0.02, call.up ? call.who : "nobody");
    } else if (!strcmp(cmd, "text") && arg) {
        if (!call.accepted) { snprintf(reply, rn, "no call"); return; }
        full(7, 0, ts_now(), (const uint8_t *)arg, (int)strlen(arg), 1);
        snprintf(reply, rn, "text sent");
    } else if (!strcmp(cmd, "hangup")) {
        if (!call.up) { snprintf(reply, rn, "no call"); return; }
        full(6, 5, ts_now(), NULL, 0, 1);
        call.up = 0;
        say("hung up on %s", call.who);
        snprintf(reply, rn, "hung up");
    } else if (!strcmp(cmd, "pace") && arg) {
        pace_us = atol(arg);
        if (pace_us < 10000 || pace_us > 40000) pace_us = 20000;
        snprintf(reply, rn, "pace %ld us", pace_us);
    } else if (!strcmp(cmd, "stats")) {
        snprintf(reply, rn, "tokens %d, call %s%s, NEWKEY1 answered %d, rx %lu, tx %lu, last: %s", ntokens, call.up ? "up with " : "none",
                 call.up ? call.who : "", call.newkey_answered, rx_frames, tx_frames, last_check);
    } else {
        snprintf(reply, rn, "unknown command");
    }
}

static int bind_sock(const char *addr, int port, int type)
{
    int s = socket(AF_INET, type, 0), one = 1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, addr, &a.sin_addr);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); exit(1); }
    if (type == SOCK_STREAM) listen(s, 4);
    return s;
}

static int ctl_client(int port, int argc, char **argv)
{
    char msg[512] = "", reply[700];
    for (int i = 0; i < argc; i++) {
        strncat(msg, argv[i], sizeof msg - strlen(msg) - 2);
        if (i + 1 < argc) strcat(msg, " ");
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
    int iport = 4569, aport = 4580, ctlport = 4599, i = 1, client = 0;
    if (argc > 1 && !strcmp(argv[1], "ctl")) { client = 1; i = 2; }
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) iport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) aport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) ctlport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-w") && i + 1 < argc) snprintf(portal_pw, sizeof portal_pw, "%s", argv[++i]);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) snprintf(iax_secret, sizeof iax_secret, "%s", argv[++i]);
        else { fprintf(stderr, "usage: asnode [-p IAXPORT] [-t APIPORT] [-c CTLPORT] [-w PASSWORD] [-s SECRET] | asnode ctl [-c CTLPORT] COMMAND\n"); return 2; }
    }
    if (client) return ctl_client(ctlport, argc - i, argv + i);
    srand((unsigned)time(NULL));
    udp = bind_sock("127.0.0.1", iport, SOCK_DGRAM);
    api = bind_sock("127.0.0.1", aport, SOCK_STREAM);
    ctl = bind_sock("127.0.0.1", ctlport, SOCK_DGRAM);
    say("node %s on %d, token API on %d, commands on 127.0.0.1:%d%s", NODE, iport, aport, ctlport, iax_secret[0] ? ", IAX secret set" : "");
    for (;;) {
        struct pollfd p[3] = {{udp, POLLIN, 0}, {api, POLLIN, 0}, {ctl, POLLIN, 0}};
        poll(p, 3, out.active ? 5 : 100);
        long long now = now_us();
        if (p[0].revents & POLLIN) {
            uint8_t b[1500];
            struct sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t r = recvfrom(udp, b, sizeof b, 0, (struct sockaddr *)&a, &al);
            if (r > 0) from_station(b, (int)r, &a);
        }
        if (p[1].revents & POLLIN) {
            int fd = accept(api, NULL, NULL);
            if (fd >= 0) api_serve(fd);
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
        play_tick(now);
    }
}
