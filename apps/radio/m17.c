// SPDX-License-Identifier: AGPL-3.0-or-later
/* m17: M17 addresses, stream packets and the reflector client. See m17.h for
 * the parts of the M17 specification each follows.
 *
 * Link reasons (RADIO-DESIGN.md, Connection), as net.c: unreachable,
 * login_refused (NACK, or a callsign M17 cannot carry), link_lost. A refused
 * connection is not tried again by itself. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "m17.h"

#define CONN_MS 5000             /* an answer to CONN */
#define PONG_MS 5000             /* our own keep-alive: Part II asks for one at least every 10 s */
#define LOST_MS 30000            /* nothing from the reflector for this long: it has gone (Part II) */
#define RETRY_FIRST_MS 2000
#define RETRY_MAX_MS 60000

enum { S_IDLE, S_CONN, S_UP, S_WAIT, S_REFUSED };

/* ---------- addresses and packets ---------- */

uint16_t m17_crc(const uint8_t *p, int n)
{
    /* Part I, CRC: x^16 + x^14 + x^12 + x^11 + x^8 + x^5 + x^4 + x^2 + 1, from 0xFFFF, MSB first */
    uint16_t c = 0xFFFF;
    for (int i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int b = 0; b < 8; b++) c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x5935 : c << 1);
    }
    return c;
}

static const char ALPHABET[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";   /* Part I, the M17 alphabet */

int m17_addr_is_broadcast(const uint8_t a[6])
{
    for (int i = 0; i < 6; i++) if (a[i] != 0xFF) return 0;
    return 1;
}

/* the base-40 value of up to max characters, first character least significant; 0 if one M17 has not got */
static uint64_t base40(const char *call, size_t n)
{
    uint64_t v = 0;
    for (size_t i = n; i-- > 0;) {
        char c = call[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        const char *at = c ? strchr(ALPHABET, c) : NULL;
        if (!at) return 0;
        v = v * 40 + (uint64_t)(at - ALPHABET);
    }
    return v;
}

#define M17_HASH 0xEE6B28000000ULL       /* 40^9: '#' first, as in #PARROT */
#define M17_HASH_LAST 0xF46108FFFFFFULL  /* '#' and eight dots */

int m17_addr_encode(const char *call, uint8_t a[6])
{
    if (!strcmp(call, "ALL") || !strcmp(call, "@ALL") || !strcmp(call, "all") || !strcmp(call, "@all")) {
        memset(a, 0xFF, 6);
        return 0;
    }
    size_t n = strlen(call);
    while (n && call[n - 1] == ' ') n--;
    /* Part I, Callsign Encoding: from the last character to the first, each times 40.
     * A '#' first is the extended range: 40^9 and the rest, up to eight more. */
    int hash = n && call[0] == '#';
    if (hash) { call++; n--; }
    if (n == 0 || n > (size_t)(hash ? M17_CALL_MAX - 1 : M17_CALL_MAX)) return -1;
    uint64_t v = base40(call, n);
    if (!v) return -1;
    if (hash) v += M17_HASH;
    for (int i = 5; i >= 0; i--) { a[i] = (uint8_t)v; v >>= 8; }
    return 0;
}

void m17_addr_decode(const uint8_t a[6], char *out)
{
    uint64_t v = 0;
    for (int i = 0; i < 6; i++) v = v << 8 | a[i];
    if (m17_addr_is_broadcast(a)) { strcpy(out, "ALL"); return; }
    if (v == 0 || v > M17_HASH_LAST) {   /* reserved: not an address with a text form */
        snprintf(out, 16, "?%012llX", (unsigned long long)v);
        return;
    }
    int k = 0;
    if (v >= M17_HASH) { out[k++] = '#'; v -= M17_HASH; }
    while (v && k < M17_CALL_MAX) { out[k++] = ALPHABET[v % 40]; v /= 40; }
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
}

int m17_is(const uint8_t *p, int len, const char *magic)
{
    return len >= 4 && !memcmp(p, magic, 4);
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* Part II, Stream Mode Packets: MAGIC, SID, LSD (DST, SRC, TYPE, META), FN, payload, CRC */
void m17_stream_pack(const struct m17_stream *s, uint8_t o[M17_PKT_LEN])
{
    memcpy(o, "M17 ", 4);
    put16(o + 4, s->sid);
    memcpy(o + 6, s->dst, 6);
    memcpy(o + 12, s->src, 6);
    put16(o + 18, s->type);
    memcpy(o + 20, s->meta, 14);
    put16(o + 34, s->fn);
    memcpy(o + 36, s->payload, M17_PAYLOAD);
    put16(o + 52, m17_crc(o, 52));
}

int m17_stream_unpack(const uint8_t *p, int len, struct m17_stream *s)
{
    /* 55 bytes is a stream between reflectors, with the origin's module after it (Part II) */
    if ((len != M17_PKT_LEN && len != M17_PKT_LEN + 1) || !m17_is(p, len, "M17 ")) return -1;
    if (m17_crc(p, M17_PKT_LEN) != 0) return -1;
    s->sid = get16(p + 4);
    memcpy(s->dst, p + 6, 6);
    memcpy(s->src, p + 12, 6);
    s->type = get16(p + 18);
    memcpy(s->meta, p + 20, 14);
    s->fn = get16(p + 34);
    memcpy(s->payload, p + 36, M17_PAYLOAD);
    return 0;
}

/* ---------- the reflector client ---------- */

void m17net_init(struct m17net *n)
{
    memset(n, 0, sizeof *n);
    n->fd = -1;
}

static void tell(struct m17net *n, enum net_link link, const char *code, const char *text)
{
    n->link = link;
    if (n->on_link) n->on_link(n->ctx, link, code, text);
}

static void send_raw(struct m17net *n, const void *p, size_t len)
{
    if (n->fd >= 0 && send(n->fd, p, len, 0) > 0) n->tx_packets++;
}

/* a control packet with our address: PONG, DISC */
static void send_ctl(struct m17net *n, const char *magic)
{
    uint8_t p[10];
    memcpy(p, magic, 4);
    memcpy(p + 4, n->me, 6);
    send_raw(n, p, sizeof p);
}

static void close_sock(struct m17net *n)
{
    if (n->fd >= 0) close(n->fd);
    n->fd = -1;
}

static void retry(struct m17net *n, long long now, const char *code, const char *text)
{
    close_sock(n);
    n->step = S_WAIT;
    n->retry_at = now + n->retry_ms * 1000LL;
    n->retry_ms = n->retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : n->retry_ms * 2;
    tell(n, NET_CONNECTING, code, text);
}

static void begin(struct m17net *n, long long now)
{
    struct addrinfo hints, *res = NULL;
    char port[8];
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    snprintf(port, sizeof port, "%d", n->cfg.port);
    if (getaddrinfo(n->cfg.host, port, &hints, &res) != 0 || !res) {
        retry(n, now, "unreachable", "Server not found");
        return;
    }
    memcpy(&n->addr, res->ai_addr, sizeof n->addr);
    freeaddrinfo(res);
    n->fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (n->fd < 0 || connect(n->fd, (struct sockaddr *)&n->addr, sizeof n->addr) < 0) {
        retry(n, now, "unreachable", "No route to server");
        return;
    }
    fcntl(n->fd, F_SETFL, O_NONBLOCK);
    /* Part II, CONN: our address and the module, 11 bytes */
    uint8_t p[11];
    memcpy(p, "CONN", 4);
    memcpy(p + 4, n->me, 6);
    p[10] = (uint8_t)n->cfg.module;
    send_raw(n, p, sizeof p);
    n->step = S_CONN;
    n->deadline = now + CONN_MS * 1000LL;
    tell(n, NET_CONNECTING, NULL, NULL);
}

void m17net_start(struct m17net *n, const struct m17net_cfg *cfg, long long now)
{
    m17net_stop(n);
    n->cfg = *cfg;
    n->retry_ms = RETRY_FIRST_MS;
    if (cfg->callsign[0] == '#' || m17_addr_encode(cfg->callsign, n->me) < 0 || m17_addr_is_broadcast(n->me)) {   /* '#' is for services, not a station */
        n->step = S_REFUSED;
        tell(n, NET_DOWN, "login_refused", "Callsign not usable in M17");
        return;
    }
    if (cfg->module < 'A' || cfg->module > 'Z') {
        n->step = S_REFUSED;
        tell(n, NET_DOWN, "login_refused", "No reflector module");
        return;
    }
    begin(n, now);
}

void m17net_stop(struct m17net *n)
{
    if (n->fd >= 0 && n->step == S_UP) send_ctl(n, "DISC");   /* no wait for its answer: we are going */
    close_sock(n);
    n->step = S_IDLE;
    if (n->link != NET_DOWN) tell(n, NET_DOWN, NULL, NULL);
}

int m17net_fd(const struct m17net *n) { return n->fd; }

static void up(struct m17net *n, long long now)
{
    n->step = S_UP;
    n->retry_ms = RETRY_FIRST_MS;
    n->last_rx = now;
    n->next_pong = now + PONG_MS * 1000LL;
    tell(n, NET_UP, NULL, NULL);
}

void m17net_read(struct m17net *n, long long now)
{
    uint8_t p[512];
    for (;;) {
        if (n->fd < 0) return;
        ssize_t r = recv(n->fd, p, sizeof p, 0);
        if (r < 0) {
            if (errno == EAGAIN || errno == EINTR) return;
            int was_up = n->step == S_UP;
            retry(n, now, was_up ? "link_lost" : "unreachable", was_up ? "Link lost" : "No answer from server");
            return;
        }
        int len = (int)r;
        n->rx_packets++;
        if (n->step == S_CONN) {
            if (m17_is(p, len, "ACKN")) up(n, now);
            else if (m17_is(p, len, "NACK")) {
                close_sock(n);
                n->step = S_REFUSED;
                tell(n, NET_DOWN, "login_refused", "Refused by reflector");
                return;
            }
            continue;
        }
        if (n->step != S_UP) continue;
        n->last_rx = now;
        if (m17_is(p, len, "M17 ")) {
            struct m17_stream s;
            if (m17_stream_unpack(p, len, &s) == 0 && n->on_stream) n->on_stream(n->ctx, &s);
        } else if (m17_is(p, len, "PING")) {
            send_ctl(n, "PONG");
            n->next_pong = now + PONG_MS * 1000LL;
        } else if (m17_is(p, len, "DISC")) {
            /* the reflector is going, or has dropped us: connect again later */
            retry(n, now, "link_lost", "Reflector closed the link");
            return;
        } else if (m17_is(p, len, "NACK")) {
            /* it no longer knows us */
            close_sock(n);
            begin(n, now);
            return;
        }
    }
}

void m17net_tick(struct m17net *n, long long now)
{
    switch (n->step) {
    case S_CONN:
        if (now >= n->deadline) retry(n, now, "unreachable", "No answer from server");
        break;
    case S_UP:
        if (now - n->last_rx > LOST_MS * 1000LL) { retry(n, now, "link_lost", "Link lost"); break; }
        if (now >= n->next_pong) {
            send_ctl(n, "PONG");
            n->next_pong = now + PONG_MS * 1000LL;
        }
        break;
    case S_WAIT:
        if (now >= n->retry_at) begin(n, now);
        break;
    }
}

int m17net_send(struct m17net *n, const struct m17_stream *s)
{
    uint8_t p[M17_PKT_LEN];
    if (n->step != S_UP) return -1;
    m17_stream_pack(s, p);
    send_raw(n, p, sizeof p);
    return 0;
}
