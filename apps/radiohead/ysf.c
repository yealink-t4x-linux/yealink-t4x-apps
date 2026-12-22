// SPDX-License-Identifier: AGPL-3.0-or-later
/* ysf: System Fusion frames and a YSF reflector client. See ysf.h. */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "ysf.h"

static const uint8_t SYNC[5] = {0xD4, 0x71, 0xC9, 0x63, 0x4D};
/* the whitening: XORed over the DCH, CSD and VCH before their CRC or coding */
static const uint8_t WHITEN[20] = {0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F,
                                   0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8};
/* where AMBE+2's three words sit in DMR's 72 bits */
static const uint8_t DMR_A[24] = {0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 60, 64, 68, 1, 5, 9, 13, 17, 21};
static const uint8_t DMR_B[23] = {25, 29, 33, 37, 41, 45, 49, 53, 57, 61, 65, 69, 2, 6, 10, 14, 18, 22, 26, 30, 34, 38, 42};
static const uint8_t DMR_C[25] = {46, 50, 54, 58, 62, 66, 70, 3, 7, 11, 15, 19, 23, 27, 31, 35, 39, 43, 47, 51, 55, 59, 63, 67, 71};

#define PAYLOAD 30                /* bytes: the sync and FICH come first */

static int bit(const uint8_t *p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1; }
static void setbit(uint8_t *p, int i, int v)
{
    if (v) p[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
    else p[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
}

/* ---------- Golay(23,12) and (24,12) ---------- */

#define GOLAY_POLY 0xC75          /* x^11 + x^10 + x^6 + x^5 + x^4 + x^2 + 1 */

static uint32_t golay_rem(uint32_t v)   /* v: 23 bits; the remainder mod the polynomial */
{
    for (int i = 22; i >= 11; i--)
        if (v & (1u << i)) v ^= (uint32_t)GOLAY_POLY << (i - 11);
    return v & 0x7FF;
}

uint32_t ysf_golay23_encode(uint32_t d)
{
    d &= 0xFFF;
    return d << 11 | golay_rem(d << 11);
}

static int weight(uint32_t v) { int n = 0; while (v) { n += (int)(v & 1); v >>= 1; } return n; }

uint32_t ysf_golay24_encode(uint32_t d)
{
    uint32_t c = ysf_golay23_encode(d);
    return c << 1 | (uint32_t)(weight(c) & 1);
}

/* The code is perfect: every syndrome is one error pattern of weight 3 or less. */
static uint32_t syndromes[2048];
static int syn_ready;

static void syn_make(void)
{
    syndromes[0] = 0;
    for (int a = 0; a < 23; a++) {
        uint32_t e1 = 1u << a;
        syndromes[golay_rem(e1)] = e1;
        for (int b = a + 1; b < 23; b++) {
            uint32_t e2 = e1 | 1u << b;
            syndromes[golay_rem(e2)] = e2;
            for (int c = b + 1; c < 23; c++) {
                uint32_t e3 = e2 | 1u << c;
                syndromes[golay_rem(e3)] = e3;
            }
        }
    }
    syn_ready = 1;
}

int ysf_golay23_decode(uint32_t c, uint32_t *d)
{
    if (!syn_ready) syn_make();
    c &= 0x7FFFFF;
    uint32_t e = syndromes[golay_rem(c)];
    *d = (c ^ e) >> 11;
    return weight(e);
}

int ysf_golay24_decode(uint32_t c, uint32_t *d)
{
    int errs = ysf_golay23_decode(c >> 1, d);
    /* with the parity bit the word's weight is even: three mended and odd is four, too many */
    uint32_t fixed = ysf_golay24_encode(*d);
    int total = weight((fixed ^ c) & 0xFFFFFF);
    if (total > 3) return -1;
    return errs > total ? errs : total;
}

/* ---------- AMBE+2's scrambling of its second word ---------- */

uint32_t ysf_prng(uint32_t a)
{
    uint32_t pr = 16 * (a & 0xFFF), mask = 0;
    for (int i = 1; i <= 23; i++) {
        pr = (173 * pr + 13849) & 0xFFFF;
        mask = mask << 1 | (pr >> 15);
    }
    return mask;
}

/* ---------- CRC, convolutional code ---------- */

uint16_t ysf_crc(const uint8_t *p, int n)
{
    uint16_t crc = 0;
    for (int i = 0; i < n; i++) {
        crc ^= (uint16_t)(p[i] << 8);
        for (int k = 0; k < 8; k++) crc = crc & 0x8000 ? (uint16_t)(crc << 1 ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return (uint16_t)~crc;
}

static void crc_add(uint8_t *p, int n)   /* n: with the two bytes of CRC at the end */
{
    uint16_t c = ysf_crc(p, n - 2);
    p[n - 2] = (uint8_t)(c >> 8);
    p[n - 1] = (uint8_t)c;
}

static int crc_ok(const uint8_t *p, int n)
{
    uint16_t c = ysf_crc(p, n - 2);
    return p[n - 2] == (uint8_t)(c >> 8) && p[n - 1] == (uint8_t)c;
}

/* K = 5, rate 1/2: G1 = 1 + D^3 + D^4, G2 = 1 + D + D^2 + D^4. A state is the
 * last four bits in, the newest at bit 0. */
static int g1(int s, int d) { return (d ^ (s >> 2) ^ (s >> 3)) & 1; }
static int g2(int s, int d) { return (d ^ s ^ (s >> 1) ^ (s >> 3)) & 1; }

void ysf_conv_encode(const uint8_t *in, uint8_t *out, int nbits)
{
    int s = 0;
    for (int i = 0; i < nbits; i++) {
        int d = bit(in, i);
        setbit(out, 2 * i, g1(s, d));
        setbit(out, 2 * i + 1, g2(s, d));
        s = ((s << 1) | d) & 15;
    }
}

/* hard-decision Viterbi from state 0, ending in state 0 (the coder's four zero tail bits) */
void ysf_viterbi(const uint8_t *in, int npairs, uint8_t *out, int nbits)
{
    unsigned metric[16], next[16];
    uint16_t choice[200];         /* for each step, which predecessor each state came from */
    for (int s = 0; s < 16; s++) metric[s] = s ? 1000 : 0;
    if (npairs > 200) npairs = 200;
    for (int t = 0; t < npairs; t++) {
        int r0 = bit(in, 2 * t), r1 = bit(in, 2 * t + 1);
        choice[t] = 0;
        for (int ns = 0; ns < 16; ns++) {
            int d = ns & 1;
            unsigned best = ~0u;
            for (int x = 0; x < 2; x++) {
                int s = (ns >> 1) | (x << 3);
                unsigned m = metric[s] + (unsigned)(g1(s, d) != r0) + (unsigned)(g2(s, d) != r1);
                if (m < best) { best = m; if (x) choice[t] |= (uint16_t)(1u << ns); else choice[t] &= (uint16_t)~(1u << ns); }
            }
            next[ns] = best;
        }
        memcpy(metric, next, sizeof metric);
    }
    int s = 0;
    for (int t = npairs - 1; t >= 0; t--) {
        if (t < nbits) setbit(out, t, s & 1);
        int x = (choice[t] >> s) & 1;
        s = (s >> 1) | (x << 3);
    }
}

/* ---------- interleaving ---------- */

/* the coded bits as pairs, pair i at (i % rows) * 40 + (i / rows) * 2 */
static void interleave(const uint8_t *coded, uint8_t *out, int pairs, int rows)
{
    for (int i = 0; i < pairs; i++) {
        int n = (i % rows) * 40 + (i / rows) * 2;
        setbit(out, n, bit(coded, 2 * i));
        setbit(out, n + 1, bit(coded, 2 * i + 1));
    }
}

static void deinterleave(const uint8_t *in, uint8_t *coded, int pairs, int rows)
{
    for (int i = 0; i < pairs; i++) {
        int n = (i % rows) * 40 + (i / rows) * 2;
        setbit(coded, 2 * i, bit(in, n));
        setbit(coded, 2 * i + 1, bit(in, n + 1));
    }
}

/* ---------- FICH ---------- */

void ysf_sync_put(uint8_t frame[YSF_FRAME]) { memcpy(frame, SYNC, sizeof SYNC); }

void ysf_fich_put(uint8_t frame[YSF_FRAME], const struct ysf_fich *f)
{
    uint8_t b[6], c[13], conv[25], out[25];
    b[0] = (uint8_t)((f->fi & 3) << 6 | (f->cs & 3) << 4 | (f->cm & 3) << 2 | (f->bn & 3));
    b[1] = (uint8_t)((f->bt & 3) << 6 | (f->fn & 7) << 3 | (f->ft & 7));
    b[2] = (uint8_t)((f->dev & 1) << 6 | (f->mr & 7) << 3 | (f->voip & 1) << 2 | (f->dt & 3));
    b[3] = (uint8_t)((f->sql & 1) << 7 | (f->sq & 0x7F));
    crc_add(b, 6);
    uint32_t w[4] = {(uint32_t)(b[0] << 4 | b[1] >> 4), (uint32_t)((b[1] & 15) << 8 | b[2]),
                     (uint32_t)(b[3] << 4 | b[4] >> 4), (uint32_t)((b[4] & 15) << 8 | b[5])};
    for (int i = 0; i < 4; i++) {
        uint32_t g = ysf_golay24_encode(w[i]);
        c[3 * i] = (uint8_t)(g >> 16); c[3 * i + 1] = (uint8_t)(g >> 8); c[3 * i + 2] = (uint8_t)g;
    }
    c[12] = 0;
    memset(conv, 0, sizeof conv);
    ysf_conv_encode(c, conv, 100);
    memset(out, 0, sizeof out);
    interleave(conv, out, 100, 5);
    memcpy(frame + 5, out, 25);
}

int ysf_fich_get(const uint8_t frame[YSF_FRAME], struct ysf_fich *f)
{
    uint8_t conv[25], c[13], b[6];
    deinterleave(frame + 5, conv, 100, 5);
    memset(c, 0, sizeof c);
    ysf_viterbi(conv, 100, c, 96);
    uint32_t w[4];
    for (int i = 0; i < 4; i++) {
        uint32_t g = (uint32_t)(c[3 * i] << 16 | c[3 * i + 1] << 8 | c[3 * i + 2]);
        if (ysf_golay24_decode(g, &w[i]) < 0) return -1;
    }
    b[0] = (uint8_t)(w[0] >> 4); b[1] = (uint8_t)((w[0] & 15) << 4 | w[1] >> 8); b[2] = (uint8_t)w[1];
    b[3] = (uint8_t)(w[2] >> 4); b[4] = (uint8_t)((w[2] & 15) << 4 | w[3] >> 8); b[5] = (uint8_t)w[3];
    if (!crc_ok(b, 6)) return -1;
    f->fi = b[0] >> 6; f->cs = (b[0] >> 4) & 3; f->cm = (b[0] >> 2) & 3; f->bn = b[0] & 3;
    f->bt = b[1] >> 6; f->fn = (b[1] >> 3) & 7; f->ft = b[1] & 7;
    f->dev = (b[2] >> 6) & 1; f->mr = (b[2] >> 3) & 7; f->voip = (b[2] >> 2) & 1; f->dt = b[2] & 3;
    f->sql = b[3] >> 7; f->sq = b[3] & 0x7F;
    return 0;
}

/* ---------- CSD and DCH: whitened, a CRC, coded, interleaved, spread over the blocks ---------- */

/* n data bytes (10 or 20) to rows*40 bits, spread a row's worth per 18-byte block at off */
static void dch_code(uint8_t *payload, int off, const uint8_t *data, int n)
{
    uint8_t t[23], conv[45], out[45];
    int pairs = n * 8 + 20, rows = pairs / 20, per = rows;   /* 100 pairs, 5 rows of 5 bytes; 180, 9 of 9 */
    for (int i = 0; i < n; i++) t[i] = data[i] ^ WHITEN[i];
    crc_add(t, n + 2);
    t[n + 2] = 0;
    memset(conv, 0, sizeof conv);
    ysf_conv_encode(t, conv, pairs);
    memset(out, 0, sizeof out);
    interleave(conv, out, pairs, rows);
    for (int i = 0; i < 5; i++) memcpy(payload + off + 18 * i, out + per * i, (size_t)per);
}

static int dch_decode(const uint8_t *payload, int off, uint8_t *data, int n)
{
    uint8_t in[45], conv[45], t[23];
    int pairs = n * 8 + 20, rows = pairs / 20, per = rows;
    for (int i = 0; i < 5; i++) memcpy(in + per * i, payload + off + 18 * i, (size_t)per);
    deinterleave(in, conv, pairs, rows);
    memset(t, 0, sizeof t);
    ysf_viterbi(conv, pairs, t, n * 8 + 16);
    if (!crc_ok(t, n + 2)) return -1;
    for (int i = 0; i < n; i++) data[i] = t[i] ^ WHITEN[i];
    return 0;
}

void ysf_csd_put(uint8_t frame[YSF_FRAME], const uint8_t csd1[20], const uint8_t csd2[20])
{
    dch_code(frame + PAYLOAD, 0, csd1, 20);
    dch_code(frame + PAYLOAD, 9, csd2, 20);
}

int ysf_csd_get(const uint8_t frame[YSF_FRAME], uint8_t csd1[20], uint8_t csd2[20])
{
    int r = 0;
    if (dch_decode(frame + PAYLOAD, 0, csd1, 20) == 0) r |= 1;
    if (dch_decode(frame + PAYLOAD, 9, csd2, 20) == 0) r |= 2;
    return r;
}

void ysf_dch_put(uint8_t frame[YSF_FRAME], const uint8_t dch[YSF_CALL]) { dch_code(frame + PAYLOAD, 0, dch, 10); }
int ysf_dch_get(const uint8_t frame[YSF_FRAME], uint8_t dch[YSF_CALL]) { return dch_decode(frame + PAYLOAD, 0, dch, 10); }

/* ---------- voice ---------- */

void ysf_ambe_words(const uint8_t ambe[YSF_AMBE], uint32_t *a, uint32_t *b, uint32_t *c)
{
    uint32_t ra = 0, rb = 0, rc = 0;
    for (int i = 0; i < 24; i++) ra = ra << 1 | (uint32_t)bit(ambe, DMR_A[i]);
    for (int i = 0; i < 23; i++) rb = rb << 1 | (uint32_t)bit(ambe, DMR_B[i]);
    for (int i = 0; i < 25; i++) rc = rc << 1 | (uint32_t)bit(ambe, DMR_C[i]);
    if (ysf_golay24_decode(ra, a) < 0) *a = ra >> 12;   /* past mending: take it as it is */
    rb ^= ysf_prng(*a);
    ysf_golay23_decode(rb, b);
    *c = rc;
}

void ysf_ambe_frame(uint32_t a, uint32_t b, uint32_t c, uint8_t ambe[YSF_AMBE])
{
    uint32_t ra = ysf_golay24_encode(a), rb = ysf_golay23_encode(b) ^ ysf_prng(a);
    memset(ambe, 0, YSF_AMBE);
    for (int i = 0; i < 24; i++) setbit(ambe, DMR_A[i], (int)(ra >> (23 - i)) & 1);
    for (int i = 0; i < 23; i++) setbit(ambe, DMR_B[i], (int)(rb >> (22 - i)) & 1);
    for (int i = 0; i < 25; i++) setbit(ambe, DMR_C[i], (int)(c >> (24 - i)) & 1);
}

/* the VCH: a's 12 bits, b's 12 and c's first 3 each sent three times (81
 * bits), then c's other 22, then a zero; whitened, then interleaved 26 by 4 */
void ysf_vch_put(uint8_t frame[YSF_FRAME], int n, const uint8_t ambe[YSF_AMBE])
{
    uint32_t a, b, c;
    uint8_t v[13];
    ysf_ambe_words(ambe, &a, &b, &c);
    uint32_t tripled = a << 15 | b << 3 | c >> 22;   /* 27 bits */
    memset(v, 0, sizeof v);
    for (int i = 0; i < 27; i++) {
        int s = (int)(tripled >> (26 - i)) & 1;
        setbit(v, 3 * i, s); setbit(v, 3 * i + 1, s); setbit(v, 3 * i + 2, s);
    }
    for (int i = 0; i < 22; i++) setbit(v, 81 + i, (int)(c >> (21 - i)) & 1);
    for (int i = 0; i < 13; i++) v[i] ^= WHITEN[i];
    uint8_t *p = frame + PAYLOAD;
    int off = 40 + 144 * n;
    for (int i = 0; i < 104; i++) setbit(p, off + (i % 26) * 4 + i / 26, bit(v, i));
}

int ysf_vch_get(const uint8_t frame[YSF_FRAME], int n, uint8_t ambe[YSF_AMBE])
{
    uint8_t v[13];
    const uint8_t *p = frame + PAYLOAD;
    int off = 40 + 144 * n, mended = 0;
    memset(v, 0, sizeof v);
    for (int i = 0; i < 104; i++) setbit(v, i, bit(p, off + (i % 26) * 4 + i / 26));
    for (int i = 0; i < 13; i++) v[i] ^= WHITEN[i];
    uint32_t tripled = 0, rest = 0;
    for (int i = 0; i < 27; i++) {
        int votes = bit(v, 3 * i) + bit(v, 3 * i + 1) + bit(v, 3 * i + 2);
        if (votes == 1 || votes == 2) mended++;
        tripled = tripled << 1 | (uint32_t)(votes >= 2);
    }
    for (int i = 0; i < 22; i++) rest = rest << 1 | (uint32_t)bit(v, 81 + i);
    uint32_t a = tripled >> 15, b = (tripled >> 3) & 0xFFF, c = (tripled & 7) << 22 | rest;
    ysf_ambe_frame(a, b, c, ambe);
    return mended;
}

/* ---------- network packets ---------- */

static void put_call(uint8_t *p, const char *s)
{
    memset(p, ' ', YSF_CALL);
    for (int i = 0; i < YSF_CALL && s[i]; i++) p[i] = (uint8_t)s[i];
}

static void get_call(const uint8_t *p, char *s)
{
    int n = YSF_CALL;
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == 0)) n--;
    for (int i = 0; i < n; i++) s[i] = p[i] >= 0x20 && p[i] < 0x7F ? (char)p[i] : '?';
    s[n] = 0;
}

int ysf_packet_pack(const struct ysf_packet *p, uint8_t out[YSF_NET_LEN])
{
    memcpy(out, "YSFD", 4);
    put_call(out + 4, p->gateway);
    put_call(out + 14, p->src);
    put_call(out + 24, p->dst);
    out[34] = (uint8_t)((p->count & 0x7F) << 1 | (p->end ? 1 : 0));
    memcpy(out + 35, p->frame, YSF_FRAME);
    return YSF_NET_LEN;
}

int ysf_packet_unpack(const uint8_t *in, int n, struct ysf_packet *p)
{
    if (n < YSF_NET_LEN || memcmp(in, "YSFD", 4)) return -1;
    get_call(in + 4, p->gateway);
    get_call(in + 14, p->src);
    get_call(in + 24, p->dst);
    p->count = in[34] >> 1;
    p->end = in[34] & 1;
    memcpy(p->frame, in + 35, YSF_FRAME);
    return 0;
}

int ysf_ctl_pack(const char *magic, const char *callsign, uint8_t out[14])
{
    memcpy(out, magic, 4);
    put_call(out + 4, callsign);
    return 14;
}

/* ---------- the reflector client ---------- */

enum { S_IDLE, S_LINK, S_UP, S_WAIT, S_REFUSED };
#define POLL_MS 5000              /* YSFGateway's */
#define LINK_MS 6000              /* polls unanswered this long: not there */
#define LOST_MS 60000             /* nothing from the reflector this long, as YSFReflector's own timeout */
#define RETRY_FIRST_MS 2000
#define RETRY_MAX_MS 60000

void ysfnet_init(struct ysfnet *n)
{
    memset(n, 0, sizeof *n);
    n->fd = -1;
}

static void tell(struct ysfnet *n, enum net_link link, const char *code, const char *text)
{
    n->link = link;
    if (n->on_link) n->on_link(n->ctx, link, code, text);
}

static void send_raw(struct ysfnet *n, const void *p, size_t len)
{
    if (n->fd >= 0 && send(n->fd, p, len, 0) > 0) n->tx_packets++;
}

static void send_ctl(struct ysfnet *n, const char *magic)
{
    uint8_t p[14];
    ysf_ctl_pack(magic, n->cfg.callsign, p);
    send_raw(n, p, sizeof p);
}

static void close_sock(struct ysfnet *n)
{
    if (n->fd >= 0) close(n->fd);
    n->fd = -1;
}

static void retry(struct ysfnet *n, long long now, const char *code, const char *text)
{
    close_sock(n);
    n->step = S_WAIT;
    n->retry_at = now + n->retry_ms * 1000LL;
    n->retry_ms = n->retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : n->retry_ms * 2;
    tell(n, NET_CONNECTING, code, text);
}

static void begin(struct ysfnet *n, long long now)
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
    send_ctl(n, "YSFP");
    n->step = S_LINK;
    n->deadline = now + LINK_MS * 1000LL;
    n->next_poll = now + 1000000LL;   /* while linking, once a second */
    tell(n, NET_CONNECTING, NULL, NULL);
}

void ysfnet_start(struct ysfnet *n, const struct ysfnet_cfg *cfg, long long now)
{
    ysfnet_stop(n);
    n->cfg = *cfg;
    n->retry_ms = RETRY_FIRST_MS;
    n->name[0] = 0;
    size_t len = strlen(cfg->callsign);
    if (!len || len > YSF_CALL) {
        n->step = S_REFUSED;
        tell(n, NET_DOWN, "login_refused", "Callsign not usable in YSF");
        return;
    }
    begin(n, now);
}

void ysfnet_stop(struct ysfnet *n)
{
    if (n->fd >= 0 && n->step == S_UP) send_ctl(n, "YSFU");
    close_sock(n);
    n->step = S_IDLE;
    if (n->link != NET_DOWN) tell(n, NET_DOWN, NULL, NULL);
}

int ysfnet_fd(const struct ysfnet *n) { return n->fd; }

void ysfnet_read(struct ysfnet *n, long long now)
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
        if (len < 4) continue;
        if (!memcmp(p, "YSFP", 4)) {
            n->last_rx = now;
            if (n->step == S_LINK) {
                char name[YSF_CALL + 1] = "";
                if (len >= 14) get_call(p + 4, name);
                snprintf(n->name, sizeof n->name, "%s", name);
                n->step = S_UP;
                n->retry_ms = RETRY_FIRST_MS;
                n->next_poll = now + POLL_MS * 1000LL;
                tell(n, NET_UP, NULL, NULL);
            }
            continue;
        }
        if (n->step != S_UP) continue;
        n->last_rx = now;
        if (!memcmp(p, "YSFD", 4)) {
            struct ysf_packet k;
            if (ysf_packet_unpack(p, len, &k) == 0 && n->on_packet) n->on_packet(n->ctx, &k);
        } else if (!memcmp(p, "YSFU", 4)) {
            retry(n, now, "link_lost", "Reflector closed the link");
            return;
        }
        /* YSFO, YSFI, YSFS and the rest: nothing for us */
    }
}

void ysfnet_tick(struct ysfnet *n, long long now)
{
    switch (n->step) {
    case S_LINK:
        if (now >= n->deadline) { retry(n, now, "unreachable", "No answer from server"); break; }
        if (now >= n->next_poll) { send_ctl(n, "YSFP"); n->next_poll = now + 1000000LL; }
        break;
    case S_UP:
        if (now - n->last_rx > LOST_MS * 1000LL) { retry(n, now, "link_lost", "Link lost"); break; }
        if (now >= n->next_poll) { send_ctl(n, "YSFP"); n->next_poll = now + POLL_MS * 1000LL; }
        break;
    case S_WAIT:
        if (now >= n->retry_at) begin(n, now);
        break;
    }
}

int ysfnet_send(struct ysfnet *n, const struct ysf_packet *k)
{
    uint8_t p[YSF_NET_LEN];
    if (n->step != S_UP) return -1;
    ysf_packet_pack(k, p);
    send_raw(n, p, sizeof p);
    return 0;
}
