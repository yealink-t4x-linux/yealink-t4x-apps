// SPDX-License-Identifier: AGPL-3.0-or-later
/* rfppp: PPP, IPv4 and UDP over a serial line (rfppp.h). */
#include "rfppp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define P_LCP 0xC021
#define P_IPCP 0x8021
#define P_IP 0x0021
enum { C_REQ = 1, C_ACK, C_NAK, C_REJ, C_TERM_REQ, C_TERM_ACK, C_CODE_REJ, C_PROTO_REJ, C_ECHO_REQ, C_ECHO_REP, C_DISCARD };
#define RESTART_MS 3000
#define MAX_CONFIGURE 10
#define ECHO_MS 15000
#define DEAD_MS 60000

static long long last_now;        /* the time of the last call in, for what is sent from inside */

uint16_t ppp_fcs16(uint16_t fcs, const uint8_t *b, size_t n)
{
    while (n--) {
        fcs ^= *b++;
        for (int k = 0; k < 8; k++) fcs = (fcs & 1) ? (uint16_t)((fcs >> 1) ^ 0x8408) : (uint16_t)(fcs >> 1);
    }
    return fcs;
}

void ppp_ip_str(uint32_t ip, char *out, size_t n)
{
    snprintf(out, n, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
}

static void put16(uint8_t *b, unsigned v) { b[0] = (uint8_t)(v >> 8); b[1] = (uint8_t)v; }
static void put32(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v; }
static unsigned get16(const uint8_t *b) { return (unsigned)b[0] << 8 | b[1]; }
static uint32_t get32(const uint8_t *b) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }

/* one frame out: FF 03, the protocol, the information, the FCS, escaped and flagged */
static void send_frame(struct ppp *p, unsigned proto, const uint8_t *data, size_t n)
{
    static uint8_t raw[PPP_FRAME_MAX], out[PPP_FRAME_MAX * 2 + 4];
    if (n + 6 > sizeof raw) return;
    raw[0] = 0xFF; raw[1] = 0x03;
    put16(raw + 2, proto);
    memcpy(raw + 4, data, n);
    uint16_t fcs = ppp_fcs16(0xFFFF, raw, n + 4) ^ 0xFFFF;
    raw[n + 4] = (uint8_t)(fcs & 0xFF);
    raw[n + 5] = (uint8_t)(fcs >> 8);
    uint32_t accm = proto == P_LCP ? 0xFFFFFFFFu : p->tx_accm;   /* LCP always escapes every control byte */
    size_t o = 0;
    out[o++] = 0x7E;
    for (size_t i = 0; i < n + 6; i++) {
        uint8_t c = raw[i];
        if (c == 0x7E || c == 0x7D || (c < 0x20 && (accm >> c) & 1)) { out[o++] = 0x7D; out[o++] = c ^ 0x20; }
        else out[o++] = c;
    }
    out[o++] = 0x7E;
    p->frames_out++;
    if (p->write) p->write(p->ctx, out, o);
}

/* an LCP or IPCP packet: code, id, length, data */
static void send_cp(struct ppp *p, unsigned proto, int code, uint8_t id, const uint8_t *data, size_t n)
{
    uint8_t b[256];
    if (n + 4 > sizeof b) return;
    b[0] = (uint8_t)code; b[1] = id;
    put16(b + 2, (unsigned)(n + 4));
    if (n) memcpy(b + 4, data, n);
    send_frame(p, proto, b, n + 4);
}

static void layer_down(struct ppp *p, const char *why)
{
    int was = p->ipcp_up;              /* IPCP open: the link was up, whatever LCP is now */
    p->ipcp_up = 0;
    p->ipcp.st = PL_CLOSED;
    p->ipcp.timer = 0;
    if (was && p->on_state) p->on_state(p->ctx, 0, why);
}

/* our Configure-Request for a layer */
static void send_request(struct ppp *p, unsigned proto)
{
    struct ppp_layer *l = proto == P_LCP ? &p->lcp : &p->ipcp;
    uint8_t o[32];
    size_t n = 0;
    if (proto == P_LCP) {
        if (!(l->rejected & (1u << 2))) { o[n++] = 2; o[n++] = 6; put32(o + n, p->want_accm); n += 4; }
        if (!(l->rejected & (1u << 5))) { o[n++] = 5; o[n++] = 6; put32(o + n, p->magic); n += 4; }
    } else {
        if (!(l->rejected & (1u << 3))) { o[n++] = 3; o[n++] = 6; put32(o + n, p->my_ip); n += 4; }
    }
    l->id++;
    l->tries++;
    l->timer = last_now + RESTART_MS;
    if (l->st == PL_CLOSED || l->st == PL_OPENED) l->st = PL_REQ_SENT;
    send_cp(p, proto, C_REQ, l->id, o, n);
}

static void lcp_opened(struct ppp *p)
{
    p->lcp_up = 1;
    p->rx_accm = (p->lcp.rejected & (1u << 2)) ? 0xFFFFFFFFu : p->want_accm;
    p->last_rx = p->echo_at = last_now;
    p->ipcp.st = PL_CLOSED;
    p->ipcp.tries = 0;
    send_request(p, P_IPCP);
}

static void ipcp_opened(struct ppp *p)
{
    p->ipcp_up = 1;
    if (p->on_state) p->on_state(p->ctx, 1, "up");
}

/* the peer's Configure-Request: Ack, Nak or Reject it */
static void on_request(struct ppp *p, unsigned proto, uint8_t id, const uint8_t *o, size_t n)
{
    struct ppp_layer *l = proto == P_LCP ? &p->lcp : &p->ipcp;
    uint8_t nak[64], rej[64];
    size_t nn = 0, nr = 0;
    uint32_t accm = 0xFFFFFFFFu, magic = 0, addr = 0;
    int have_addr = 0;
    for (size_t i = 0; i + 2 <= n;) {
        uint8_t t = o[i], len = o[i + 1];
        if (len < 2 || i + len > n) { send_cp(p, proto, C_REJ, id, o + i, n - i); return; }
        const uint8_t *v = o + i + 2;
        int ok = 0;
        if (proto == P_LCP) {
            if (t == 1 && len == 4) ok = 1;                                     /* MRU: ours are small */
            else if (t == 2 && len == 6) { accm = get32(v); ok = 1; }
            else if (t == 5 && len == 6) {
                magic = get32(v);
                if (magic == 0 || magic == p->magic) {                      /* a looped-back line, or none */
                    if (nn + 6 <= sizeof nak) { nak[nn++] = 5; nak[nn++] = 6; put32(nak + nn, p->magic ^ 0x5A5A5A5Au); nn += 4; }
                    ok = 2;
                } else ok = 1;
            }
        } else {
            if (t == 3 && len == 6) {
                addr = get32(v);
                have_addr = 1;
                ok = 1;
                if (p->radio && p->peer_ip && addr != p->peer_ip) {        /* the radio says who the host is */
                    if (nn + 6 <= sizeof nak) { nak[nn++] = 3; nak[nn++] = 6; put32(nak + nn, p->peer_ip); nn += 4; }
                    ok = 2;
                } else if (!p->radio && addr == 0) ok = 0;                  /* the radio must give its own */
            }
        }
        if (!ok && nr + len <= sizeof rej) { memcpy(rej + nr, o + i, len); nr += len; }
        i += len;
    }
    if (nr) { send_cp(p, proto, C_REJ, id, rej, nr); if (l->st == PL_ACK_SENT) l->st = PL_REQ_SENT; return; }
    if (nn) { send_cp(p, proto, C_NAK, id, nak, nn); if (l->st == PL_ACK_SENT) l->st = PL_REQ_SENT; return; }
    send_cp(p, proto, C_ACK, id, o, n);
    if (proto == P_LCP) {
        p->peer_magic = magic;
        p->tx_accm = accm;
    } else if (have_addr && !p->radio) {
        p->peer_ip = addr;
    }
    if (l->st == PL_OPENED) {                    /* renegotiation: down, and ask again */
        if (proto == P_LCP) { p->lcp_up = 0; layer_down(p, "renegotiating"); }
        else layer_down(p, "renegotiating");
        l->tries = 0;
        send_request(p, proto);
        l->st = PL_ACK_SENT;
        return;
    }
    if (l->st == PL_ACK_RCVD) {
        l->st = PL_OPENED;
        if (proto == P_LCP) lcp_opened(p); else ipcp_opened(p);
    } else {
        if (l->st == PL_CLOSED) { l->tries = 0; send_request(p, proto); }   /* passive start: ask too */
        l->st = PL_ACK_SENT;
    }
}

static void on_cp(struct ppp *p, unsigned proto, const uint8_t *b, size_t n)
{
    struct ppp_layer *l = proto == P_LCP ? &p->lcp : &p->ipcp;
    if (n < 4) return;
    int code = b[0];
    uint8_t id = b[1];
    size_t len = get16(b + 2);
    if (len < 4 || len > n) return;
    const uint8_t *d = b + 4;
    size_t dn = len - 4;
    if (proto == P_IPCP && !p->lcp_up) return;
    switch (code) {
    case C_REQ:
        on_request(p, proto, id, d, dn);
        break;
    case C_ACK:
        if (id != l->id) break;
        l->timer = 0;
        l->tries = 0;
        if (l->st == PL_REQ_SENT) l->st = PL_ACK_RCVD;
        else if (l->st == PL_ACK_SENT) { l->st = PL_OPENED; if (proto == P_LCP) lcp_opened(p); else ipcp_opened(p); }
        break;
    case C_NAK:
    case C_REJ:
        if (id != l->id) break;
        for (size_t i = 0; i + 2 <= dn && d[i + 1] >= 2 && i + d[i + 1] <= dn; i += d[i + 1]) {
            uint8_t t = d[i];
            if (code == C_REJ) { if (t < 32) l->rejected |= 1u << t; continue; }
            if (proto == P_LCP && t == 2 && d[i + 1] == 6) p->want_accm = get32(d + i + 2);
            if (proto == P_LCP && t == 5 && d[i + 1] == 6) p->magic = get32(d + i + 2);
            if (proto == P_IPCP && t == 3 && d[i + 1] == 6 && !p->radio) p->my_ip = get32(d + i + 2);   /* the radio's choice */
        }
        if (l->st == PL_ACK_RCVD) l->st = PL_REQ_SENT;
        send_request(p, proto);
        break;
    case C_TERM_REQ:
        send_cp(p, proto, C_TERM_ACK, id, NULL, 0);
        if (proto == P_LCP) {
            p->lcp_up = 0;
            p->lcp.st = PL_CLOSED;
            p->lcp.timer = 0;
            p->ended = 1;
            layer_down(p, "the radio hung up");
        } else layer_down(p, "IPCP closed");
        break;
    case C_TERM_ACK:
        if (proto == P_LCP) { p->lcp_up = 0; p->lcp.st = PL_CLOSED; p->ended = 1; layer_down(p, "closed"); }
        break;
    case C_PROTO_REJ:
        if (proto == P_LCP && dn >= 2 && get16(d) == P_IPCP) { p->ended = 1; layer_down(p, "IPCP refused"); }
        break;
    case C_ECHO_REQ:
        if (proto == P_LCP && p->lcp_up && dn >= 4) {
            uint8_t r[64];
            size_t rn = dn > sizeof r ? sizeof r : dn;
            memcpy(r, d, rn);
            put32(r, p->magic);
            send_cp(p, P_LCP, C_ECHO_REP, id, r, rn);
        }
        break;
    case C_ECHO_REP:
    case C_DISCARD:
    case C_CODE_REJ:
        break;
    default: {   /* a code we do not know */
        uint8_t r[64];
        size_t rn = len > sizeof r ? sizeof r : len;
        memcpy(r, b, rn);
        send_cp(p, proto, C_CODE_REJ, ++p->echo_id, r, rn);
    }
    }
}

/* ---------- IPv4 ---------- */

static uint32_t sum16(uint32_t s, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i + 1 < n; i += 2) s += (uint32_t)b[i] << 8 | b[i + 1];
    if (n & 1) s += (uint32_t)b[n - 1] << 8;
    return s;
}
static uint16_t fold(uint32_t s)
{
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

static void send_ip(struct ppp *p, int proto, uint32_t dst, const uint8_t *payload, size_t n)
{
    uint8_t b[PPP_MRU];
    if (n + 20 > sizeof b) return;
    b[0] = 0x45; b[1] = 0;
    put16(b + 2, (unsigned)(n + 20));
    put16(b + 4, ++p->ip_id);
    put16(b + 6, 0x4000);              /* DF */
    b[8] = 64; b[9] = (uint8_t)proto;
    put16(b + 10, 0);
    put32(b + 12, p->my_ip);
    put32(b + 16, dst);
    put16(b + 10, fold(sum16(0, b, 20)));
    memcpy(b + 20, payload, n);
    send_frame(p, P_IP, b, n + 20);
}

int ppp_send_udp(struct ppp *p, uint32_t dst, uint16_t sport, uint16_t dport, const void *data, size_t n)
{
    uint8_t u[PPP_MRU];
    if (!ppp_up(p) || n + 28 > sizeof u) return -1;
    put16(u, sport); put16(u + 2, dport);
    put16(u + 4, (unsigned)(n + 8)); put16(u + 6, 0);
    memcpy(u + 8, data, n);
    uint8_t ph[12];
    put32(ph, p->my_ip); put32(ph + 4, dst); ph[8] = 0; ph[9] = 17; put16(ph + 10, (unsigned)(n + 8));
    uint16_t c = fold(sum16(sum16(0, ph, 12), u, n + 8));
    put16(u + 6, c ? c : 0xFFFF);
    send_ip(p, 17, dst, u, n + 8);
    return 0;
}

static void on_ip(struct ppp *p, const uint8_t *b, size_t n)
{
    if (n < 20 || (b[0] >> 4) != 4) return;
    size_t hl = (size_t)(b[0] & 15) * 4, tl = get16(b + 2);
    if (hl < 20 || tl < hl || tl > n || fold(sum16(0, b, hl)) != 0) { p->dropped++; return; }
    if ((get16(b + 6) & 0x3FFF) != 0) { p->dropped++; return; }   /* fragments: never sent to us */
    uint32_t src = get32(b + 12), dst = get32(b + 16);
    if (getenv("RF_DEBUG")) fprintf(stderr, "ppp: ip proto %u from %08x to %08x (%zu bytes), mine %08x\n", b[9], src, dst, tl, p->my_ip);
    if (dst != p->my_ip) return;
    const uint8_t *d = b + hl;
    size_t dn = tl - hl;
    if (b[9] == 17 && dn >= 8) {
        size_t ul = get16(d + 4);
        if (ul < 8 || ul > dn) { p->dropped++; return; }
        if (get16(d + 6)) {
            uint8_t ph[12];
            put32(ph, src); put32(ph + 4, dst); ph[8] = 0; ph[9] = 17; put16(ph + 10, (unsigned)ul);
            if (fold(sum16(sum16(0, ph, 12), d, ul)) != 0) { p->dropped++; return; }
        }
        if (p->on_udp) p->on_udp(p->ctx, src, (uint16_t)get16(d), (uint16_t)get16(d + 2), d + 8, ul - 8);
    } else if (b[9] == 1 && dn >= 8 && d[0] == 8) {   /* ICMP echo: answered */
        uint8_t r[PPP_MRU];
        if (dn > sizeof r) return;
        memcpy(r, d, dn);
        r[0] = 0; r[2] = r[3] = 0;
        put16(r + 2, fold(sum16(0, r, dn)));
        send_ip(p, 1, src, r, dn);
    }
}

/* ---------- framing in ---------- */

static void on_frame(struct ppp *p, const uint8_t *f, size_t n)
{
    if (getenv("RF_DEBUG") && n >= 4) fprintf(stderr, "ppp: frame %zu bytes, %02x%02x %02x%02x fcs %s\n", n, f[0], f[1], f[2], f[3],
                                     ppp_fcs16(0xFFFF, f, n) == 0xF0B8 ? "ok" : "BAD");
    if (n < 6 || ppp_fcs16(0xFFFF, f, n) != 0xF0B8) { p->bad_fcs++; return; }
    if (f[0] != 0xFF || f[1] != 0x03) { p->dropped++; return; }
    unsigned proto = get16(f + 2);
    const uint8_t *d = f + 4;
    size_t dn = n - 6;
    p->frames_in++;
    p->last_rx = last_now;
    if (proto == P_LCP) on_cp(p, P_LCP, d, dn);
    else if (proto == P_IPCP) on_cp(p, P_IPCP, d, dn);
    else if (proto == P_IP) { if (p->ipcp_up) on_ip(p, d, dn); }
    else if (p->lcp_up) {              /* IPv6CP, CCP and the rest: refused */
        uint8_t r[64];
        size_t rn = dn + 2 > sizeof r ? sizeof r : dn + 2;
        put16(r, proto);
        memcpy(r + 2, d, rn - 2);
        send_cp(p, P_LCP, C_PROTO_REJ, ++p->echo_id, r, rn);
    }
}

void ppp_input(struct ppp *p, const uint8_t *b, size_t n, long long now_ms)
{
    last_now = now_ms;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (c == 0x7E) {
            if (p->in_frame && p->rx_n > 0 && !p->esc) on_frame(p, p->rx, p->rx_n);
            p->rx_n = 0;
            p->esc = 0;
            p->in_frame = 1;
            continue;
        }
        if (!p->in_frame) continue;
        if (c == 0x7D) { p->esc = 1; continue; }
        if (c < 0x20 && !p->esc && ((p->rx_accm >> c) & 1)) continue;   /* line noise */
        if (p->esc) { c ^= 0x20; p->esc = 0; }
        if (p->rx_n < sizeof p->rx) p->rx[p->rx_n++] = c;
        else { p->in_frame = 0; p->rx_n = 0; p->dropped++; }
    }
}

void ppp_init(struct ppp *p, int radio_end, uint32_t magic)
{
    ppp_write_fn w = p->write;
    ppp_udp_fn u = p->on_udp;
    ppp_state_fn s = p->on_state;
    void *ctx = p->ctx;
    uint32_t mine = p->my_ip, peer = p->peer_ip;
    memset(p, 0, sizeof *p);
    p->write = w; p->on_udp = u; p->on_state = s; p->ctx = ctx;
    p->radio = radio_end;
    if (radio_end) { p->my_ip = mine; p->peer_ip = peer; }
    p->magic = magic ? magic : 0x52464F55u;
    p->tx_accm = p->rx_accm = 0xFFFFFFFFu;
    p->want_accm = 0;
}

void ppp_open(struct ppp *p, long long now_ms)
{
    last_now = now_ms;
    p->ended = 0;
    p->lcp.tries = 0;
    p->lcp.st = PL_CLOSED;
    send_request(p, P_LCP);
}

void ppp_close(struct ppp *p)
{
    if (p->lcp.st != PL_CLOSED) send_cp(p, P_LCP, C_TERM_REQ, ++p->echo_id, NULL, 0);
    p->lcp_up = 0;
    p->lcp.st = PL_CLOSED;
    p->lcp.timer = 0;
    p->ended = 1;
    layer_down(p, "closed");
}

void ppp_tick(struct ppp *p, long long now_ms)
{
    last_now = now_ms;
    struct ppp_layer *ls[2] = {&p->lcp, &p->ipcp};
    unsigned protos[2] = {P_LCP, P_IPCP};
    for (int k = 0; k < 2; k++) {
        struct ppp_layer *l = ls[k];
        if (!l->timer || now_ms < l->timer || l->st == PL_OPENED || l->st == PL_CLOSED) continue;
        if (l->tries >= MAX_CONFIGURE) {
            const char *why = k == 0 ? "no answer to PPP" : "no answer to IPCP";
            int was = p->ipcp_up;
            l->timer = 0;
            l->st = PL_CLOSED;
            if (k == 0) { p->ended = 1; p->lcp_up = 0; }
            layer_down(p, why);
            if (!was && p->on_state) p->on_state(p->ctx, 0, why);
            continue;
        }
        if (l->st == PL_ACK_RCVD) l->st = PL_REQ_SENT;
        send_request(p, protos[k]);
    }
    if (p->lcp_up) {
        if (now_ms - p->last_rx > DEAD_MS) {
            p->lcp_up = 0;
            p->lcp.st = PL_CLOSED;
            p->ended = 1;
            layer_down(p, "the radio stopped answering");
        } else if (now_ms - p->last_rx > ECHO_MS && now_ms - p->echo_at > ECHO_MS) {
            uint8_t m[4];
            put32(m, p->magic);
            p->echo_at = now_ms;
            send_cp(p, P_LCP, C_ECHO_REQ, ++p->echo_id, m, 4);
        }
    }
}
