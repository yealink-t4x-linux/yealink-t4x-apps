// SPDX-License-Identifier: AGPL-3.0-or-later
/* System Fusion (ysf.c) against MMDVM_CM's YSF2DMR, a second implementation
 * (tests/ysf-vectors.txt, made by tests/oracle/make-ysf-vectors.sh): the
 * Golay codes, the FICH, a header's callsigns, V/D mode 2's DCH, and AMBE+2
 * repacked between DMR and YSF. Then mending what a channel spoils, and the
 * network packets. Run by make check (test-ysf). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ysf.h"

static int checks, failed;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int unhex(const char *s, uint8_t *out, int n)
{
    for (int i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1;
        out[i] = (uint8_t)v;
    }
    return 0;
}

static void flip(uint8_t *p, int i) { p[i >> 3] ^= (uint8_t)(0x80 >> (i & 7)); }

static int vectors(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { printf("FAIL: no %s\n", path); failed++; return 0; }
    char line[1024];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        n++;
        if (line[0] == 'G') {
            unsigned d, g23, g24;
            sscanf(line + 2, "%u %x %x", &d, &g23, &g24);
            CHECK(ysf_golay23_encode(d) == g23, "golay23 %u: %06x, not %06x", d, ysf_golay23_encode(d), g23);
            CHECK(ysf_golay24_encode(d) == g24, "golay24 %u: %06x, not %06x", d, ysf_golay24_encode(d), g24);
        } else if (line[0] == 'F') {
            struct ysf_fich w, r;
            char hx[64];
            sscanf(line + 2, "%d %d %d %d %d %d %d %d %d %d %d %d %d %63s", &w.fi, &w.cs, &w.cm, &w.bn, &w.bt, &w.fn, &w.ft,
                   &w.dev, &w.mr, &w.voip, &w.dt, &w.sql, &w.sq, hx);
            uint8_t want[25], frame[YSF_FRAME];
            unhex(hx, want, 25);
            memset(frame, 0, sizeof frame);
            ysf_fich_put(frame, &w);
            CHECK(!memcmp(frame + 5, want, 25), "FICH line %d differs", n);
            memset(frame, 0, sizeof frame);
            memcpy(frame + 5, want, 25);
            CHECK(ysf_fich_get(frame, &r) == 0 && !memcmp(&r, &w, sizeof r), "FICH line %d does not read back", n);
        } else if (line[0] == 'C') {
            uint8_t c1[20], c2[20], want[90], frame[YSF_FRAME], r1[20], r2[20];
            char a[64], b[64], p[256];
            sscanf(line + 2, "%63s %63s %255s", a, b, p);
            unhex(a, c1, 20); unhex(b, c2, 20); unhex(p, want, 90);
            memset(frame, 0, sizeof frame);
            ysf_csd_put(frame, c1, c2);
            CHECK(!memcmp(frame + 30, want, 90), "CSD line %d differs", n);
            CHECK(ysf_csd_get(frame, r1, r2) == 3 && !memcmp(r1, c1, 20) && !memcmp(r2, c2, 20), "CSD line %d does not read back", n);
        } else if (line[0] == 'D') {
            uint8_t d[10], want[90], frame[YSF_FRAME], r[10];
            char a[64], p[256];
            sscanf(line + 2, "%63s %255s", a, p);
            unhex(a, d, 10); unhex(p, want, 90);
            memset(frame, 0, sizeof frame);
            ysf_dch_put(frame, d);
            CHECK(!memcmp(frame + 30, want, 90), "DCH line %d differs", n);
            CHECK(ysf_dch_get(frame, r) == 0 && !memcmp(r, d, 10), "DCH line %d does not read back", n);
        } else if (line[0] == 'V') {
            unsigned a, b, c;
            char hd[64], hv[64];
            sscanf(line + 2, "%u %u %u %63s %63s", &a, &b, &c, hd, hv);
            uint8_t dmr[9], vch[13], mine[9], frame[YSF_FRAME], back[9];
            unhex(hd, dmr, 9); unhex(hv, vch, 13);
            ysf_ambe_frame(a, b, c, mine);
            CHECK(!memcmp(mine, dmr, 9), "AMBE+2 as DMR, line %d, differs", n);
            uint32_t ra, rb, rc;
            ysf_ambe_words(dmr, &ra, &rb, &rc);
            CHECK(ra == a && rb == b && rc == c, "AMBE+2 from DMR, line %d: %x %x %x", n, ra, rb, rc);
            memset(frame, 0, sizeof frame);
            ysf_vch_put(frame, 0, dmr);
            CHECK(!memcmp(frame + 30 + 5, vch, 13), "VCH line %d differs", n);
            CHECK(ysf_vch_get(frame, 0, back) == 0 && !memcmp(back, dmr, 9), "VCH line %d does not read back", n);
        }
    }
    fclose(f);
    return n;
}

int main(int argc, char **argv)
{
    int n = vectors(argc > 1 ? argv[1] : "tests/ysf-vectors.txt");
    CHECK(n > 900, "only %d vectors", n);

    /* AMBE+2's PRNG, from MMDVM_CM's table: its first entries, less their last bit */
    CHECK(ysf_prng(0) == 0x42CC47 >> 1, "prng 0: %06x", ysf_prng(0));
    CHECK(ysf_prng(1) == 0x19D6FE >> 1, "prng 1: %06x", ysf_prng(1));
    CHECK(ysf_prng(2) == 0x304729 >> 1, "prng 2: %06x", ysf_prng(2));

    /* Golay mends three errors anywhere, and (24,12) sees four */
    srand(7);
    int mended = 1, seen4 = 1;
    for (int t = 0; t < 2000; t++) {
        uint32_t d = (uint32_t)rand() & 0xFFF, c = ysf_golay24_encode(d), e = 0, back;
        while (__builtin_popcount(e) < 1 + t % 3) e |= 1u << (rand() % 24);
        if (ysf_golay24_decode(c ^ e, &back) < 0 || back != d) mended = 0;
        while (__builtin_popcount(e) < 4) e |= 1u << (rand() % 24);
        if (ysf_golay24_decode(c ^ e, &back) >= 0) seen4 = 0;
    }
    CHECK(mended, "Golay(24,12) did not mend three errors");
    CHECK(seen4, "Golay(24,12) took four errors for good");

    /* a whole communications frame survives scattered errors: the code's job */
    uint8_t frame[YSF_FRAME], ambe[5][9], back[9], dch[10], rd[10];
    struct ysf_fich w = {YSF_FI_COMM, 2, 0, 0, 0, 3, 6, 0, 0, 1, YSF_DT_VD2, 0, 42}, r;
    memset(frame, 0, sizeof frame);
    ysf_sync_put(frame);
    ysf_fich_put(frame, &w);
    memcpy(dch, "N0CALL    ", 10);
    ysf_dch_put(frame, dch);
    for (int i = 0; i < 5; i++) {
        ysf_ambe_frame((uint32_t)rand() & 0xFFF, (uint32_t)rand() & 0xFFF, (uint32_t)rand() & 0x1FFFFFF, ambe[i]);
        ysf_vch_put(frame, i, ambe[i]);
    }
    /* one error in each FICH Golay word's span and a few in the DCH: the convolutional code takes them */
    flip(frame, 40 + 3); flip(frame, 40 + 90); flip(frame, 40 + 170);
    flip(frame, 240 + 2); flip(frame, 240 + 144 + 30);
    CHECK(ysf_fich_get(frame, &r) == 0 && r.fn == 3 && r.dt == YSF_DT_VD2 && r.sq == 42 && r.voip == 1, "FICH with errors");
    CHECK(ysf_dch_get(frame, rd) == 0 && !memcmp(rd, dch, 10), "DCH with errors");
    /* the VCH's triplets: one bit of a triplet is mended by the vote */
    int got = 1;
    for (int i = 0; i < 5; i++) if (ysf_vch_get(frame, i, back) != 0 || memcmp(back, ambe[i], 9)) got = 0;
    CHECK(got, "the five voice frames read back");
    /* the VCH of frame 2 is bits 240 + 40 + 288 on; a flipped bit is mended and counted */
    flip(frame, 240 + 288 + 40 + 0);
    CHECK(ysf_vch_get(frame, 2, back) == 1 && !memcmp(back, ambe[2], 9), "a flipped voice bit is mended");
    /* the sync */
    CHECK(frame[0] == 0xD4 && frame[4] == 0x4D, "sync");

    /* a damaged FICH is refused, not misread */
    memset(frame + 5, 0x55, 25);
    CHECK(ysf_fich_get(frame, &r) < 0, "noise is not a FICH");

    /* network packets */
    struct ysf_packet p, q;
    uint8_t pkt[YSF_NET_LEN], ctl[14];
    memset(&p, 0, sizeof p);
    snprintf(p.gateway, sizeof p.gateway, "N0CALL");
    snprintf(p.src, sizeof p.src, "N0CALL");
    snprintf(p.dst, sizeof p.dst, "ALL");
    p.count = 77;
    p.end = 1;
    memset(p.frame, 0xA5, YSF_FRAME);
    CHECK(ysf_packet_pack(&p, pkt) == 155, "YSFD is 155 bytes");
    CHECK(!memcmp(pkt, "YSFDN0CALL    N0CALL    ALL       ", 34), "YSFD's callsigns are space padded");
    CHECK(pkt[34] == (77 << 1 | 1), "the count and end bit: %02x", pkt[34]);
    CHECK(ysf_packet_unpack(pkt, sizeof pkt, &q) == 0 && !strcmp(q.src, "N0CALL") && !strcmp(q.dst, "ALL") && q.count == 77 && q.end,
          "YSFD reads back");
    CHECK(ysf_packet_unpack(pkt, 154, &q) < 0, "a short YSFD is refused");
    CHECK(ysf_ctl_pack("YSFP", "N0CALL", ctl) == 14 && !memcmp(ctl, "YSFPN0CALL    ", 14), "a poll");

    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
