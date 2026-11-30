// SPDX-License-Identifier: AGPL-3.0-or-later
/* test_dmr: dmr.c against tests/dmr-vectors.txt (made by MMDVMHost, see
 * tests/oracle), and its decoders against its encoders, with damage.
 *   test_dmr tests/dmr-vectors.txt */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../dmr.h"

static int fails, checks;

static void unhex(const char *h, uint8_t *b)
{
    for (int i = 0; i < DMR_BURST; i++) { unsigned v; sscanf(h + 2 * i, "%2x", &v); b[i] = (uint8_t)v; }
}

static void expect(const char *what, const char *line, const uint8_t *got, const uint8_t *want)
{
    checks++;
    if (!memcmp(got, want, DMR_BURST)) return;
    if (fails++ < 10) {
        printf("FAIL %s: %s  got ", what, line);
        for (int i = 0; i < DMR_BURST; i++) printf("%02x", got[i]);
        printf("\n");
    }
}

#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL " __VA_ARGS__); printf("\n"); } } while (0)

int main(int argc, char **argv)
{
    FILE *f = fopen(argc > 1 ? argv[1] : "tests/dmr-vectors.txt", "r");
    if (!f) { perror("vectors"); return 1; }
    char line[512];
    srand(1);
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        char kind[8], hex[80];
        int a, b, c, n;
        unsigned src, dst;
        uint8_t want[DMR_BURST], got[DMR_BURST];
        if (sscanf(line, "%7s", kind) != 1) continue;
        if (!strcmp(kind, "ST") && sscanf(line, "ST %d %d %70s", &a, &b, hex) == 3) {
            unhex(hex, want);
            memset(got, 0, sizeof got);
            dmr_put_slot_type(got, a, b);
            expect("slot type", line, got, want);
            int cc, dt;
            got[12] ^= 0x40; got[20] ^= 0x01;   /* two bits wrong */
            CHECK(dmr_get_slot_type(got, &cc, &dt) == 0 && cc == a && dt == b, "slot type decode %s", line);
        } else if (!strcmp(kind, "EMB") && sscanf(line, "EMB %d %d %d %70s", &a, &b, &c, hex) == 4) {
            unhex(hex, want);
            memset(got, 0, sizeof got);
            dmr_put_emb(got, a, b, c);
            expect("EMB", line, got, want);
            int cc, pi, lcss;
            got[13] ^= 0x10;   /* one bit wrong */
            CHECK(dmr_get_emb(got, &cc, &pi, &lcss) == 0 && cc == a && pi == b && lcss == c, "EMB decode %s", line);
        } else if (!strcmp(kind, "FLC") && sscanf(line, "FLC %d %d %u %u %70s", &a, &b, &src, &dst, hex) == 5) {
            unhex(hex, want);
            struct dmr_lc lc = {b, 0, 0, dst, src}, back;
            uint8_t raw[25];
            dmr_make_lc_burst(got, &lc, a, 1);
            /* the oracle's burst has only the information bits */
            dmr_get_info(got, raw);
            memset(got, 0, sizeof got);
            dmr_put_info(got, raw);
            expect("full LC", line, got, want);
            dmr_make_lc_burst(got, &lc, a, 1);
            int cc, dt;
            CHECK(dmr_get_slot_type(got, &cc, &dt) == 0 && cc == 1 && dt == a, "LC slot type %s", line);
            CHECK(dmr_get_sync(got) == DMR_SYNC_BS_DATA, "LC sync");
            /* two bits wrong, anywhere: BPTC puts them right */
            { int b1 = rand() % 98, b2 = (b1 + 1 + rand() % 97) % 98; got[b1 / 8] ^= (uint8_t)(0x80 >> (b1 % 8)); got[b2 / 8] ^= (uint8_t)(0x80 >> (b2 % 8)); }
            CHECK(dmr_read_lc_burst(got, a, &back) == 0 && back.src == src && back.dst == dst && back.flco == b,
                  "LC decode %s", line);
            CHECK(dmr_read_lc_burst(got, a == 1 ? 2 : 1, &back) < 0, "LC with the other mask must fail %s", line);
        } else if (!strcmp(kind, "ELC") && sscanf(line, "ELC %d %u %u %d %70s", &b, &src, &dst, &n, hex) == 5) {
            unhex(hex, want);
            struct dmr_lc lc = {b, 0, 0, dst, src};
            uint8_t frag[4][4];
            dmr_embedded_lc(&lc, frag);
            memset(got, 0, sizeof got);
            dmr_put_embedded(got, frag[n - 1]);
            expect("embedded LC", line, got, want);
            if (n == 4) {
                struct dmr_emb_rx rx = {{0}, 0};
                struct dmr_lc back;
                int done = 0;
                for (int k = 1; k <= 4; k++) {
                    uint8_t v[DMR_BURST];
                    static const uint8_t ambe[3][DMR_AMBE];
                    dmr_make_voice(v, k, ambe, frag, 1);
                    if (k == 2) v[15] ^= 0x04;   /* one bit wrong */
                    int cc, pi, lcss;
                    CHECK(dmr_get_emb(v, &cc, &pi, &lcss) == 0 && cc == 1, "voice EMB %d", k);
                    done = dmr_embedded_add(&rx, v, lcss, &back);
                }
                CHECK(done && back.src == src && back.dst == dst && back.flco == b, "embedded decode %s", line);
            }
        }
    }
    fclose(f);

    /* AMBE frames in and out of a voice burst */
    uint8_t a[3][DMR_AMBE], back[3][DMR_AMBE], v[DMR_BURST];
    for (int i = 0; i < 3 * DMR_AMBE; i++) a[i / DMR_AMBE][i % DMR_AMBE] = (uint8_t)rand();
    dmr_make_voice(v, 0, a, NULL, 1);
    dmr_get_ambe(v, back);
    CHECK(!memcmp(a, back, sizeof a), "AMBE round trip");
    CHECK(dmr_get_sync(v) == DMR_SYNC_BS_VOICE, "voice sync");
    /* MMDVMHost's silence burst: three silence frames around a voice sync */
    static const uint8_t silence_burst[DMR_BURST] = {
        0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B, 0xB9, 0xE8, 0x81, 0x52, 0x60, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x01, 0x73, 0x00, 0x2A, 0x6B, 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B};
    dmr_get_ambe(silence_burst, back);
    CHECK(!memcmp(back[0], dmr_ambe_silence, 9) && !memcmp(back[1], dmr_ambe_silence, 9) &&
          !memcmp(back[2], dmr_ambe_silence, 9), "silence burst holds three silence frames");

    printf("test_dmr: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
