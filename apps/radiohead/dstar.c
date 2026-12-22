// SPDX-License-Identifier: AGPL-3.0-or-later
/* dstar: D-STAR's header, slow data and reflector protocols. See dstar.h. */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "dstar.h"

const uint8_t ds_ambe_silence[DS_AMBE] = {0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8};
const uint8_t ds_end_ambe[DS_AMBE] = {0x55, 0x55, 0x55, 0x55, 0xC8, 0x7A, 0x00, 0x00, 0x00};
static const uint8_t SYNC[DS_SLOW] = {0x55, 0x2D, 0x16};
static const uint8_t SCRAMBLE[DS_SLOW] = {0x70, 0x4F, 0x93};
#define TEXT_TYPE 0x40

/* ---------- the header ---------- */

uint16_t ds_crc(const uint8_t *p, int n)
{
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = crc & 1 ? (uint16_t)(crc >> 1 ^ 0x8408) : (uint16_t)(crc >> 1);
    }
    return (uint16_t)~crc;
}

void ds_field(char *dst, int n, const char *text, char module)
{
    int i = 0;
    for (; i < n && text && text[i]; i++) dst[i] = text[i] >= 'a' && text[i] <= 'z' ? (char)(text[i] - 32) : text[i];
    for (; i < n; i++) dst[i] = ' ';
    if (module) dst[n - 1] = module;
    dst[n] = 0;
}

void ds_trim(char *dst, const char *field, int n)
{
    while (n > 0 && (field[n - 1] == ' ' || field[n - 1] == 0)) n--;
    for (int i = 0; i < n; i++) dst[i] = field[i] >= 0x20 && field[i] < 0x7F ? field[i] : '?';
    dst[n] = 0;
}

static void put_field(uint8_t *p, const char *f, int n)
{
    for (int i = 0; i < n; i++) p[i] = f[i] ? (uint8_t)f[i] : ' ';
}

static void get_field(char *f, const uint8_t *p, int n)
{
    memcpy(f, p, (size_t)n);
    f[n] = 0;
}

/* the 39 bytes before the CRC */
static void header_body(const struct ds_header *h, uint8_t *b)
{
    memcpy(b, h->flag, 3);
    put_field(b + 3, h->rpt2, 8);
    put_field(b + 11, h->rpt1, 8);
    put_field(b + 19, h->ur, 8);
    put_field(b + 27, h->my, 8);
    put_field(b + 35, h->sfx, 4);
}

static void header_read(const uint8_t *b, struct ds_header *h)
{
    memcpy(h->flag, b, 3);
    get_field(h->rpt2, b + 3, 8);
    get_field(h->rpt1, b + 11, 8);
    get_field(h->ur, b + 19, 8);
    get_field(h->my, b + 27, 8);
    get_field(h->sfx, b + 35, 4);
}

void ds_header_pack(const struct ds_header *h, uint8_t out[DS_HEADER])
{
    header_body(h, out);
    uint16_t c = ds_crc(out, 39);
    out[39] = (uint8_t)c;          /* low byte first */
    out[40] = (uint8_t)(c >> 8);
}

int ds_header_unpack(const uint8_t in[DS_HEADER], struct ds_header *h, int check)
{
    if (check) {
        uint16_t c = ds_crc(in, 39);
        if (in[39] != (uint8_t)c || in[40] != (uint8_t)(c >> 8)) return -1;
    }
    header_read(in, h);
    return 0;
}

/* ---------- slow data ---------- */

void ds_slow_put(int seq, const char *text, uint8_t out[DS_SLOW])
{
    if (seq % DS_SUPER == 0) { memcpy(out, SYNC, DS_SLOW); return; }
    /* the superframe's 60 bytes: four blocks of a type byte and five characters, then filler */
    int at = (seq % DS_SUPER - 1) * DS_SLOW;
    for (int i = 0; i < DS_SLOW; i++, at++) {
        uint8_t b = 'f';
        if (text && text[0] && at < 24) {
            int block = at / 6, pos = at % 6;
            if (pos == 0) b = (uint8_t)(TEXT_TYPE | block);
            else {
                int c = block * 5 + pos - 1;
                size_t len = strlen(text);
                b = (size_t)c < len && c < DS_TEXT ? (uint8_t)text[c] : ' ';
            }
        }
        out[i] = b ^ SCRAMBLE[i];
    }
}

void ds_slow_reset(struct ds_slow_rx *r)
{
    memset(r, 0, sizeof *r);
    memset(r->text, ' ', DS_TEXT);
    r->text[DS_TEXT] = 0;
}

int ds_slow_add(struct ds_slow_rx *r, int seq, const uint8_t in[DS_SLOW])
{
    seq %= DS_SUPER;
    if (seq == 0) { r->have_half = 0; return 0; }
    uint8_t b[DS_SLOW];
    for (int i = 0; i < DS_SLOW; i++) b[i] = in[i] ^ SCRAMBLE[i];
    if (seq % 2) {                 /* the first half of a block */
        memcpy(r->half, b, DS_SLOW);
        r->have_half = 1;
        return 0;
    }
    if (!r->have_half) return 0;
    r->have_half = 0;
    if ((r->half[0] & 0xF0) != TEXT_TYPE) return 0;
    int block = r->half[0] & 0x0F;
    if (block > 3) return 0;
    char *t = r->text + block * 5;
    t[0] = (char)r->half[1]; t[1] = (char)r->half[2];
    t[2] = (char)b[0]; t[3] = (char)b[1]; t[4] = (char)b[2];
    for (int i = 0; i < 5; i++) if ((unsigned char)t[i] < 0x20 || (unsigned char)t[i] >= 0x7F) t[i] = ' ';
    int was = r->parts == 15;
    r->parts |= 1 << block;
    return !was && r->parts == 15;
}

/* ---------- packets ---------- */

/* a callsign as seven characters and a space, the module elsewhere */
static void call8(uint8_t *p, const char *call)
{
    char f[9];
    ds_field(f, 8, call, 0);
    f[7] = ' ';
    memcpy(p, f, 8);
}

int ds_dextra_link(uint8_t out[11], const char *callsign, char module, char refl_module)
{
    call8(out, callsign);
    out[8] = (uint8_t)module;
    out[9] = (uint8_t)refl_module;
    out[10] = 0;
    return 11;
}

int ds_dextra_poll(uint8_t out[9], const char *callsign)
{
    char f[9];
    ds_field(f, 8, callsign, 0);
    memcpy(out, f, 8);
    out[8] = 0;
    return 9;
}

static void dsvt(uint8_t *out, uint8_t kind, uint16_t stream)
{
    static const uint8_t tag[12] = {'D', 'S', 'V', 'T', 0, 0, 0, 0, 0x20, 0x00, 0x01, 0x02};
    memcpy(out, tag, sizeof tag);
    out[4] = kind;
    out[12] = (uint8_t)stream;     /* as xlxd keeps it: the bytes as they lie */
    out[13] = (uint8_t)(stream >> 8);
}

int ds_dextra_header(uint8_t out[56], uint16_t stream, const struct ds_header *h)
{
    dsvt(out, 0x10, stream);
    out[14] = 0x80;
    ds_header_pack(h, out + 15);
    return 56;
}

int ds_dextra_voice(uint8_t out[27], uint16_t stream, int seq, int last, const uint8_t ambe[DS_AMBE], const uint8_t slow[DS_SLOW])
{
    dsvt(out, 0x20, stream);
    out[14] = (uint8_t)(seq % DS_SUPER | (last ? 0x40 : 0));
    if (last) {
        memcpy(out + 15, ds_end_ambe, DS_AMBE);
        memset(out + 24, 0, DS_SLOW);
    } else {
        memcpy(out + 15, ambe, DS_AMBE);
        memcpy(out + 24, slow, DS_SLOW);
    }
    return 27;
}

int ds_dcs_link(uint8_t out[519], const char *callsign, char module, char refl_module, const char *reflector)
{
    memset(out, 0, 519);
    call8(out, callsign);
    out[8] = (uint8_t)module;
    out[9] = (uint8_t)refl_module;
    out[10] = 0;
    call8(out + 11, reflector);
    static const char html[] = "<table border=\"0\" width=\"95%\"><tr><td width=\"4%\"></td><td width=\"96%\">"
                               "<font size=\"2\"><b>DONGLE</b> Yealink T4x RadioHead</font></td></tr></table>";
    memcpy(out + 19, html, sizeof html - 1);
    return 519;
}

int ds_dcs_unlink(uint8_t out[19], const char *callsign, char module, const char *reflector)
{
    call8(out, callsign);
    out[8] = (uint8_t)module;
    out[9] = ' ';
    out[10] = 0;
    call8(out + 11, reflector);
    return 19;
}

int ds_dcs_poll(uint8_t out[17], const char *callsign, char module, const char *reflector, char refl_module)
{
    char f[9];
    ds_field(f, 8, callsign, module);
    memcpy(out, f, 8);
    out[8] = 0;
    ds_field(f, 8, reflector, refl_module);
    memcpy(out + 9, f, 8);
    return 17;
}

int ds_dcs_voice(uint8_t out[100], uint16_t stream, const struct ds_header *h, int seq, int last, uint32_t count,
                 const uint8_t ambe[DS_AMBE], const uint8_t slow[DS_SLOW], const char *text)
{
    memset(out, 0, 100);
    memcpy(out, "0001", 4);
    header_body(h, out + 4);
    out[43] = (uint8_t)stream;
    out[44] = (uint8_t)(stream >> 8);
    out[45] = (uint8_t)(seq % DS_SUPER | (last ? 0x40 : 0));
    if (last) {
        memcpy(out + 46, ds_end_ambe, DS_AMBE);
        memset(out + 55, 0x55, DS_SLOW);
    } else {
        memcpy(out + 46, ambe, DS_AMBE);
        memcpy(out + 55, slow, DS_SLOW);
    }
    out[58] = (uint8_t)count;
    out[59] = (uint8_t)(count >> 8);
    out[60] = (uint8_t)(count >> 16);
    out[61] = 0x01;
    out[63] = 0x21;
    for (int i = 0; i < DS_TEXT; i++) out[64 + i] = text && i < (int)strlen(text) ? (uint8_t)text[i] : ' ';
    return 100;
}

int ds_parse(enum ds_proto p, const uint8_t *in, int n, struct ds_frame *f)
{
    memset(f, 0, sizeof *f);
    if (p == DS_DEXTRA) {
        if (n < 15 || memcmp(in, "DSVT", 4) || in[8] != 0x20) return 0;
        f->stream = (uint16_t)(in[12] | in[13] << 8);
        if (n == 56 && in[4] == 0x10) {
            if (ds_header_unpack(in + 15, &f->header, 1) < 0) return -1;
            f->is_header = 1;
            return 1;
        }
        if (n == 27 && in[4] == 0x20) {
            f->voice = 1;
            f->seq = in[14] & 0x1F;
            f->last = (in[14] & 0x40) != 0;
            memcpy(f->ambe, in + 15, DS_AMBE);
            memcpy(f->slow, in + 24, DS_SLOW);
            return f->seq < DS_SUPER ? 1 : -1;
        }
        return 0;
    }
    if (n < 100 || memcmp(in, "0001", 4)) return 0;
    header_read(in + 4, &f->header);
    f->is_header = 1;
    f->voice = 1;
    f->stream = (uint16_t)(in[43] | in[44] << 8);
    f->seq = in[45] & 0x1F;
    f->last = (in[45] & 0x40) != 0;
    memcpy(f->ambe, in + 46, DS_AMBE);
    memcpy(f->slow, in + 55, DS_SLOW);
    if (in[63] == 0x21) ds_trim(f->text, (const char *)in + 64, DS_TEXT);
    return f->seq < DS_SUPER ? 1 : -1;
}

int ds_link_answer(const uint8_t *in, int n)
{
    if (n == 14 && !memcmp(in + 10, "ACK", 3)) return 1;
    if (n == 14 && !memcmp(in + 10, "NAK", 3)) return -1;
    return 0;
}

/* ---------- the reflector client ---------- */

enum { S_IDLE, S_LINK, S_UP, S_WAIT, S_REFUSED };
#define LINK_MS 2000              /* a link unanswered this long: sent again */
#define LINK_TRIES 3
#define DEXTRA_POLL_MS 10000      /* xlxd's keepalive period for both */
#define DCS_POLL_MS 5000
#define LOST_MS 60000             /* nothing from the reflector: xlxd's own timeout */
#define RETRY_FIRST_MS 2000
#define RETRY_MAX_MS 60000

void dsnet_init(struct dsnet *n)
{
    memset(n, 0, sizeof *n);
    n->fd = -1;
}

static void tell(struct dsnet *n, enum net_link link, const char *code, const char *text)
{
    n->link = link;
    if (n->on_link) n->on_link(n->ctx, link, code, text);
}

static void send_raw(struct dsnet *n, const void *p, size_t len)
{
    if (n->fd >= 0 && send(n->fd, p, len, 0) > 0) n->tx_packets++;
}

static void send_link(struct dsnet *n, char refl_module)
{
    uint8_t p[519];
    int len;
    if (n->cfg.proto == DS_DCS) {
        if (refl_module == ' ') len = ds_dcs_unlink(p, n->cfg.callsign, n->cfg.module, n->cfg.reflector);
        else len = ds_dcs_link(p, n->cfg.callsign, n->cfg.module, refl_module, n->cfg.reflector);
    } else {
        len = ds_dextra_link(p, n->cfg.callsign, n->cfg.module, refl_module);
    }
    send_raw(n, p, (size_t)len);
}

static void send_poll(struct dsnet *n)
{
    uint8_t p[17];
    int len = n->cfg.proto == DS_DCS ? ds_dcs_poll(p, n->cfg.callsign, n->cfg.module, n->cfg.reflector, n->cfg.refl_module)
                                     : ds_dextra_poll(p, n->cfg.callsign);
    send_raw(n, p, (size_t)len);
}

static void close_sock(struct dsnet *n)
{
    if (n->fd >= 0) close(n->fd);
    n->fd = -1;
}

static void retry(struct dsnet *n, long long now, const char *code, const char *text)
{
    close_sock(n);
    n->step = S_WAIT;
    n->retry_at = now + n->retry_ms * 1000LL;
    n->retry_ms = n->retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : n->retry_ms * 2;
    tell(n, NET_CONNECTING, code, text);
}

static void begin(struct dsnet *n, long long now)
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
    send_link(n, n->cfg.refl_module);
    n->step = S_LINK;
    n->deadline = now + LINK_MS * 1000LL;
    n->next_poll = LINK_TRIES;   /* while linking: tries left */
    tell(n, NET_CONNECTING, NULL, NULL);
}

void dsnet_start(struct dsnet *n, const struct dsnet_cfg *cfg, long long now)
{
    dsnet_stop(n);
    n->cfg = *cfg;
    n->retry_ms = RETRY_FIRST_MS;
    size_t len = strlen(cfg->callsign);
    if (!len || len > 7) {
        n->step = S_REFUSED;
        tell(n, NET_DOWN, "login_refused", "Callsign not usable in D-STAR");
        return;
    }
    if (cfg->refl_module < 'A' || cfg->refl_module > 'Z') {
        n->step = S_REFUSED;
        tell(n, NET_DOWN, "login_refused", "No reflector module");
        return;
    }
    begin(n, now);
}

void dsnet_stop(struct dsnet *n)
{
    if (n->fd >= 0 && n->step == S_UP) send_link(n, ' ');
    close_sock(n);
    n->step = S_IDLE;
    if (n->link != NET_DOWN) tell(n, NET_DOWN, NULL, NULL);
}

int dsnet_fd(const struct dsnet *n) { return n->fd; }

void dsnet_read(struct dsnet *n, long long now)
{
    uint8_t p[1024];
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
        int ans = ds_link_answer(p, len);
        if (n->step == S_LINK) {
            if (ans > 0) {
                n->step = S_UP;
                n->retry_ms = RETRY_FIRST_MS;
                n->last_rx = now;
                n->next_poll = now;   /* one at once, as a repeater does */
                tell(n, NET_UP, NULL, NULL);
            } else if (ans < 0) {
                close_sock(n);
                n->step = S_REFUSED;
                tell(n, NET_DOWN, "login_refused", "Refused by reflector");
                return;
            }
            continue;
        }
        if (n->step != S_UP) continue;
        n->last_rx = now;
        if (ans < 0) {   /* it no longer knows us */
            retry(n, now, "link_lost", "Reflector dropped the link");
            return;
        }
        struct ds_frame f;
        if (ds_parse(n->cfg.proto, p, len, &f) == 1 && n->on_frame) n->on_frame(n->ctx, &f);
        /* keepalives and the rest only show it is there */
    }
}

void dsnet_tick(struct dsnet *n, long long now)
{
    switch (n->step) {
    case S_LINK:
        if (now < n->deadline) break;
        if (--n->next_poll <= 0) { retry(n, now, "unreachable", "No answer from server"); break; }
        send_link(n, n->cfg.refl_module);
        n->deadline = now + LINK_MS * 1000LL;
        break;
    case S_UP:
        if (now - n->last_rx > LOST_MS * 1000LL) { retry(n, now, "link_lost", "Link lost"); break; }
        if (now >= n->next_poll) {
            send_poll(n);
            n->next_poll = now + (n->cfg.proto == DS_DCS ? DCS_POLL_MS : DEXTRA_POLL_MS) * 1000LL;
        }
        break;
    case S_WAIT:
        if (now >= n->retry_at) begin(n, now);
        break;
    }
}

void dsnet_tx_header(const struct dsnet *n, const char *ur, const char *suffix, struct ds_header *h)
{
    memset(h, 0, sizeof *h);
    ds_field(h->rpt2, 8, n->cfg.reflector, n->cfg.refl_module);
    ds_field(h->rpt1, 8, n->cfg.callsign, n->cfg.module);
    ds_field(h->ur, 8, ur && ur[0] ? ur : "CQCQCQ", 0);
    ds_field(h->my, 8, n->cfg.callsign, 0);
    ds_field(h->sfx, 4, suffix, 0);
}

int dsnet_send_header(struct dsnet *n, uint16_t stream, const struct ds_header *h)
{
    if (n->step != S_UP) return -1;
    if (n->cfg.proto == DS_DCS) {
        n->tx_header = *h;
        return 0;
    }
    uint8_t p[56];
    ds_dextra_header(p, stream, h);
    send_raw(n, p, sizeof p);
    send_raw(n, p, sizeof p);
    return 0;
}

int dsnet_send_voice(struct dsnet *n, uint16_t stream, int seq, int last, const uint8_t ambe[DS_AMBE], const uint8_t slow[DS_SLOW])
{
    if (n->step != S_UP) return -1;
    uint8_t p[100];
    int len;
    if (n->cfg.proto == DS_DCS) len = ds_dcs_voice(p, stream, &n->tx_header, seq, last, n->dcs_count++, ambe, slow, n->cfg.text);
    else len = ds_dextra_voice(p, stream, seq, last, ambe, slow);
    send_raw(n, p, (size_t)len);
    return 0;
}
