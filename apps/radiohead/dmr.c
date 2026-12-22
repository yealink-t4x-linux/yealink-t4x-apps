// SPDX-License-Identifier: AGPL-3.0-or-later
/* dmr: DMR burst coding. See dmr.h. Checked against MMDVMHost's encoders by
 * tests/test_dmr.c with tests/dmr-vectors.txt. */
#include <string.h>
#include "dmr.h"

const uint8_t dmr_ambe_silence[DMR_AMBE] = {0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B};

void dmr_lc_pack(const struct dmr_lc *lc, uint8_t o[9])
{
    o[0] = (uint8_t)(lc->flco & 0x3F);
    o[1] = (uint8_t)lc->fid;
    o[2] = (uint8_t)lc->options;
    o[3] = (uint8_t)(lc->dst >> 16); o[4] = (uint8_t)(lc->dst >> 8); o[5] = (uint8_t)lc->dst;
    o[6] = (uint8_t)(lc->src >> 16); o[7] = (uint8_t)(lc->src >> 8); o[8] = (uint8_t)lc->src;
}

void dmr_lc_unpack(const uint8_t b[9], struct dmr_lc *lc)
{
    lc->flco = b[0] & 0x3F;
    lc->fid = b[1];
    lc->options = b[2];
    lc->dst = (uint32_t)b[3] << 16 | (uint32_t)b[4] << 8 | b[5];
    lc->src = (uint32_t)b[6] << 16 | (uint32_t)b[7] << 8 | b[8];
}

/* ---------- Hamming codes, on arrays of 0/1 ---------- */

static void ham15113(uint8_t *d)
{
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    d[12] = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9];
    d[13] = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10];
    d[14] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10];
}

static void ham1393(uint8_t *d)
{
    d[9] = d[0] ^ d[1] ^ d[3] ^ d[5] ^ d[6];
    d[10] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7];
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    d[12] = d[0] ^ d[2] ^ d[4] ^ d[5] ^ d[8];
}

static void ham16114(uint8_t *d)
{
    d[11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
    d[12] = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9];
    d[13] = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10];
    d[14] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10];
    d[15] = d[0] ^ d[2] ^ d[5] ^ d[6] ^ d[8] ^ d[9] ^ d[10];
}

/* Correct one bit of a word of n bits, k of them data, made by enc. Returns
 * 0 if it was good, 1 if a bit was put right, -1 if it cannot be. */
static int ham_fix(uint8_t *d, int n, int k, void (*enc)(uint8_t *))
{
    uint8_t t[16];
    memcpy(t, d, (size_t)n);
    enc(t);
    unsigned syn = 0;
    for (int i = k; i < n; i++) syn = syn << 1 | (unsigned)(t[i] ^ d[i]);
    if (!syn) return 0;
    for (int bit = 0; bit < n; bit++) {
        memcpy(t, d, (size_t)n);
        t[bit] ^= 1;
        enc(t);
        unsigned s = 0;
        for (int i = k; i < n; i++) s = s << 1 | (unsigned)(t[i] ^ (d[i] ^ (i == bit)));
        if (!s) { d[bit] ^= 1; return 1; }
    }
    return -1;
}

/* ---------- BPTC(196,96) ---------- */
/* Before interleaving: bit 0 unused, then 13 rows of 15. Row 0 holds three
 * reserved bits and 8 of data, rows 1 to 8 hold 11 each, each row ends in
 * Hamming(15,11) parity; rows 9 to 12 are Hamming(13,9) parity down each column. */

static void bptc_place(const uint8_t *in96, uint8_t *m)
{
    int pos = 0;
    memset(m, 0, 196);
    for (int a = 4; a <= 11; a++) m[a] = (uint8_t)dmr_bit(in96, pos++);
    for (int r = 1; r <= 8; r++)
        for (int c = 0; c < 11; c++) m[1 + 15 * r + c] = (uint8_t)dmr_bit(in96, pos++);
}

void dmr_bptc_encode(const uint8_t in96[12], uint8_t out196[25])
{
    uint8_t m[196], col[13];
    bptc_place(in96, m);
    for (int r = 0; r < 9; r++) ham15113(m + 1 + 15 * r);
    for (int c = 0; c < 15; c++) {
        for (int r = 0; r < 9; r++) col[r] = m[1 + c + 15 * r];
        ham1393(col);
        for (int r = 9; r < 13; r++) m[1 + c + 15 * r] = col[r];
    }
    memset(out196, 0, 25);
    for (int a = 0; a < 196; a++) dmr_set(out196, (a * 181) % 196, m[a]);
}

int dmr_bptc_decode(const uint8_t in196[25], uint8_t out96[12])
{
    uint8_t m[196], col[13];
    for (int a = 0; a < 196; a++) m[a] = (uint8_t)dmr_bit(in196, (a * 181) % 196);
    int bad = 0;
    for (int pass = 0; pass < 5; pass++) {
        int fixed = 0;
        bad = 0;
        for (int c = 0; c < 15; c++) {
            for (int r = 0; r < 13; r++) col[r] = m[1 + c + 15 * r];
            int f = ham_fix(col, 13, 9, ham1393);
            if (f > 0) { fixed = 1; for (int r = 0; r < 13; r++) m[1 + c + 15 * r] = col[r]; }
            if (f < 0) bad = 1;
        }
        for (int r = 0; r < 9; r++) {
            int f = ham_fix(m + 1 + 15 * r, 15, 11, ham15113);
            if (f > 0) fixed = 1;
            if (f < 0) bad = 1;
        }
        if (!fixed) break;
    }
    memset(out96, 0, 12);
    int pos = 0;
    for (int a = 4; a <= 11; a++) dmr_set(out96, pos++, m[a]);
    for (int r = 1; r <= 8; r++)
        for (int c = 0; c < 11; c++) dmr_set(out96, pos++, m[1 + 15 * r + c]);
    return bad ? -1 : 0;
}

/* ---------- RS(12,9) over GF(256), x^8+x^4+x^3+x^2+1 ---------- */

static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    while (b) {
        if (b & 1) p ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1D : 0));
        b >>= 1;
    }
    return p;
}

void dmr_rs129(const uint8_t in[9], uint8_t out[3])
{
    /* generator (x+a)(x+a^2)(x+a^3) = x^3 + 14x^2 + 56x + 64 */
    static const uint8_t g[3] = {64, 56, 14};
    uint8_t p[3] = {0, 0, 0};
    for (int i = 0; i < 9; i++) {
        uint8_t f = in[i] ^ p[2];
        p[2] = p[1] ^ gmul(g[2], f);
        p[1] = p[0] ^ gmul(g[1], f);
        p[0] = gmul(g[0], f);
    }
    out[0] = p[2]; out[1] = p[1]; out[2] = p[0];
}

/* ---------- burst fields ---------- */

static void put_bits(uint8_t *b, int at, uint64_t v, int n)
{
    for (int i = 0; i < n; i++) dmr_set(b, at + i, (int)((v >> (n - 1 - i)) & 1));
}

static uint64_t get_bits(const uint8_t *b, int at, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v = v << 1 | (uint64_t)dmr_bit(b, at + i);
    return v;
}

void dmr_put_sync(uint8_t *b, uint64_t sync) { put_bits(b, 108, sync, 48); }
uint64_t dmr_get_sync(const uint8_t *b) { return get_bits(b, 108, 48); }

/* Golay(20,8) for the slot type, and QR(16,7) for the EMB: the parity of each
 * data bit, from the top one down. Both codes are linear, so a word's parity
 * is the XOR of its bits' rows. */
static const uint16_t golay_rows[8] = {0x3da, 0xd99, 0x6cd, 0x367, 0xdc6, 0xa97, 0x93e, 0x8eb};
static const uint16_t qr_rows[7] = {0x04f, 0x11e, 0x1b7, 0x1e2, 0x1c9, 0x0e5, 0x073};

static unsigned golay2087(unsigned d)
{
    unsigned p = 0;
    for (int i = 0; i < 8; i++) if (d & (0x80u >> i)) p ^= golay_rows[i];
    return d << 12 | p;
}

static unsigned qr1676(unsigned d)
{
    unsigned p = 0;
    for (int i = 0; i < 7; i++) if (d & (0x40u >> i)) p ^= qr_rows[i];
    return d << 9 | p;
}

static int popcount(unsigned v) { int n = 0; while (v) { n += v & 1; v >>= 1; } return n; }

/* the nearest codeword, if it is close enough: Golay(20,8) corrects 3, QR(16,7) 2 */
static int nearest(unsigned w, int kbits, unsigned (*enc)(unsigned), int t)
{
    int best = -1, bestd = 99;
    for (unsigned d = 0; d < (1u << kbits); d++) {
        int dist = popcount(enc(d) ^ w);
        if (dist < bestd) { bestd = dist; best = (int)d; }
    }
    return bestd <= t ? best : -1;
}

void dmr_put_slot_type(uint8_t *b, int cc, int dtype)
{
    unsigned w = golay2087((unsigned)((cc & 15) << 4 | (dtype & 15)));
    put_bits(b, 98, w >> 10, 10);
    put_bits(b, 156, w & 0x3FF, 10);
}

int dmr_get_slot_type(const uint8_t *b, int *cc, int *dtype)
{
    unsigned w = (unsigned)(get_bits(b, 98, 10) << 10 | get_bits(b, 156, 10));
    int d = nearest(w, 8, golay2087, 3);
    if (d < 0) return -1;
    *cc = d >> 4; *dtype = d & 15;
    return 0;
}

void dmr_put_emb(uint8_t *b, int cc, int pi, int lcss)
{
    unsigned w = qr1676((unsigned)((cc & 15) << 3 | (pi & 1) << 2 | (lcss & 3)));
    put_bits(b, 108, w >> 8, 8);
    put_bits(b, 148, w & 0xFF, 8);
}

int dmr_get_emb(const uint8_t *b, int *cc, int *pi, int *lcss)
{
    unsigned w = (unsigned)(get_bits(b, 108, 8) << 8 | get_bits(b, 148, 8));
    int d = nearest(w, 7, qr1676, 2);
    if (d < 0) return -1;
    *cc = d >> 3; *pi = (d >> 2) & 1; *lcss = d & 3;
    return 0;
}

void dmr_put_info(uint8_t *b, const uint8_t raw[25])
{
    for (int i = 0; i < 98; i++) dmr_set(b, i, dmr_bit(raw, i));
    for (int i = 0; i < 98; i++) dmr_set(b, 166 + i, dmr_bit(raw, 98 + i));
}

void dmr_get_info(const uint8_t *b, uint8_t raw[25])
{
    memset(raw, 0, 25);
    for (int i = 0; i < 98; i++) dmr_set(raw, i, dmr_bit(b, i));
    for (int i = 0; i < 98; i++) dmr_set(raw, 98 + i, dmr_bit(b, 166 + i));
}

/* ---------- full LC ---------- */

static uint8_t lc_mask(int dtype) { return dtype == DMR_DT_TERMINATOR ? 0x99 : 0x96; }

static void full_lc_info(const struct dmr_lc *lc, int dtype, uint8_t raw[25])
{
    uint8_t d[12], p[3];
    dmr_lc_pack(lc, d);
    dmr_rs129(d, p);
    for (int i = 0; i < 3; i++) d[9 + i] = p[i] ^ lc_mask(dtype);
    dmr_bptc_encode(d, raw);
}

void dmr_make_lc_burst(uint8_t *b, const struct dmr_lc *lc, int dtype, int cc)
{
    uint8_t raw[25];
    memset(b, 0, DMR_BURST);
    full_lc_info(lc, dtype, raw);
    dmr_put_info(b, raw);
    dmr_put_slot_type(b, cc, dtype);
    dmr_put_sync(b, DMR_SYNC_BS_DATA);
}

int dmr_read_lc_burst(const uint8_t *b, int dtype, struct dmr_lc *lc)
{
    uint8_t raw[25], d[12], p[3];
    dmr_get_info(b, raw);
    if (dmr_bptc_decode(raw, d) < 0) return -1;
    dmr_rs129(d, p);
    for (int i = 0; i < 3; i++) if ((uint8_t)(d[9 + i] ^ lc_mask(dtype)) != p[i]) return -1;
    dmr_lc_unpack(d, lc);
    return 0;
}

/* ---------- embedded LC ---------- */
/* 72 bits of LC and a 5-bit checksum (the sum of its bytes, mod 31) in seven
 * rows of Hamming(16,11), an eighth row of column parity, sent down the
 * columns: 128 bits, 32 in each of bursts B to E. */

static void emb_matrix(const uint8_t lc9[9], uint8_t *m)
{
    unsigned sum = 0;
    for (int i = 0; i < 9; i++) sum += lc9[i];
    unsigned crc = sum % 31;
    memset(m, 0, 128);
    int b = 0;
    for (int r = 0; r < 7; r++) {
        int n = r < 2 ? 11 : 10;
        for (int c = 0; c < n; c++) m[16 * r + c] = (uint8_t)dmr_bit(lc9, b++);
    }
    m[42] = (crc >> 4) & 1; m[58] = (crc >> 3) & 1; m[74] = (crc >> 2) & 1; m[90] = (crc >> 1) & 1; m[106] = crc & 1;
    for (int r = 0; r < 7; r++) ham16114(m + 16 * r);
    for (int c = 0; c < 16; c++) {
        uint8_t x = 0;
        for (int r = 0; r < 7; r++) x ^= m[16 * r + c];
        m[112 + c] = x;
    }
}

void dmr_embedded_lc(const struct dmr_lc *lc, uint8_t frag[4][4])
{
    uint8_t lc9[9], m[128];
    dmr_lc_pack(lc, lc9);
    emb_matrix(lc9, m);
    memset(frag, 0, 16);
    int b = 0;
    for (int a = 0; a < 128; a++) {
        dmr_set(frag[a / 32], a % 32, m[b]);
        b += 16;
        if (b > 127) b -= 127;
    }
}

void dmr_put_embedded(uint8_t *b, const uint8_t frag[4])
{
    for (int i = 0; i < 32; i++) dmr_set(b, 116 + i, frag ? dmr_bit(frag, i) : 0);
}

int dmr_embedded_add(struct dmr_emb_rx *rx, const uint8_t *burst, int lcss, struct dmr_lc *lc)
{
    if (lcss == DMR_LCSS_FIRST) rx->have = 0;
    else if (lcss == DMR_LCSS_SINGLE || rx->have == 0) { rx->have = 0; return 0; }
    if (rx->have >= 4) { rx->have = 0; return 0; }
    for (int i = 0; i < 32; i++) dmr_set(rx->raw, rx->have * 32 + i, dmr_bit(burst, 116 + i));
    rx->have++;
    if (lcss != DMR_LCSS_LAST) return 0;
    if (rx->have != 4) { rx->have = 0; return 0; }
    rx->have = 0;
    uint8_t m[128];
    int b = 0;
    for (int a = 0; a < 128; a++) {
        m[b] = (uint8_t)dmr_bit(rx->raw, a);
        b += 16;
        if (b > 127) b -= 127;
    }
    for (int r = 0; r < 7; r++) if (ham_fix(m + 16 * r, 16, 11, ham16114) < 0) return 0;
    uint8_t lc9[9] = {0};
    int k = 0;
    for (int r = 0; r < 7; r++) {
        int n = r < 2 ? 11 : 10;
        for (int c = 0; c < n; c++) dmr_set(lc9, k++, m[16 * r + c]);
    }
    unsigned crc = (unsigned)(m[42] << 4 | m[58] << 3 | m[74] << 2 | m[90] << 1 | m[106]), sum = 0;
    for (int i = 0; i < 9; i++) sum += lc9[i];
    if (sum % 31 != crc) return 0;
    dmr_lc_unpack(lc9, lc);
    return 1;
}

/* ---------- voice ---------- */

void dmr_get_ambe(const uint8_t *b, uint8_t a[3][DMR_AMBE])
{
    memset(a, 0, 3 * DMR_AMBE);
    for (int i = 0; i < 72; i++) dmr_set(a[0], i, dmr_bit(b, i));
    for (int i = 0; i < 36; i++) dmr_set(a[1], i, dmr_bit(b, 72 + i));
    for (int i = 0; i < 36; i++) dmr_set(a[1], 36 + i, dmr_bit(b, 156 + i));
    for (int i = 0; i < 72; i++) dmr_set(a[2], i, dmr_bit(b, 192 + i));
}

void dmr_put_ambe(uint8_t *b, const uint8_t a[3][DMR_AMBE])
{
    for (int i = 0; i < 72; i++) dmr_set(b, i, dmr_bit(a[0], i));
    for (int i = 0; i < 36; i++) dmr_set(b, 72 + i, dmr_bit(a[1], i));
    for (int i = 0; i < 36; i++) dmr_set(b, 156 + i, dmr_bit(a[1], 36 + i));
    for (int i = 0; i < 72; i++) dmr_set(b, 192 + i, dmr_bit(a[2], i));
}

void dmr_make_voice(uint8_t *b, int n, const uint8_t a[3][DMR_AMBE], const uint8_t frag[4][4], int cc)
{
    memset(b, 0, DMR_BURST);
    dmr_put_ambe(b, a);
    if (n == 0) { dmr_put_sync(b, DMR_SYNC_BS_VOICE); return; }
    static const int lcss[6] = {0, DMR_LCSS_FIRST, DMR_LCSS_CONT, DMR_LCSS_CONT, DMR_LCSS_LAST, DMR_LCSS_SINGLE};
    dmr_put_emb(b, cc, 0, lcss[n]);
    dmr_put_embedded(b, n >= 1 && n <= 4 && frag ? frag[n - 1] : NULL);
}
