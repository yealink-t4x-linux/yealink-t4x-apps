// SPDX-License-Identifier: AGPL-3.0-or-later
/* D-STAR (dstar.c): the header's CRC against MMDVMHost's
 * (tests/dstar-vectors.txt, made by tests/oracle/make-dstar-vectors.sh) and
 * the CRC's own check value; the slow data's text message as ircDDBGateway
 * lays it out, and its filler as ircDDBGateway's NULL_SLOW_DATA; and the
 * DExtra and DCS packets as xlxd reads them. Run by make check (test-dstar). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../dstar.h"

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

int main(int argc, char **argv)
{
    /* CRC-16/X.25's check value */
    CHECK(ds_crc((const uint8_t *)"123456789", 9) == 0x906E, "check value: %04x", ds_crc((const uint8_t *)"123456789", 9));

    /* MMDVMHost's header CRCs */
    FILE *f = fopen(argc > 1 ? argv[1] : "tests/dstar-vectors.txt", "r");
    char line[256];
    int n = 0, same = 1;
    while (f && fgets(line, sizeof line, f)) {
        uint8_t h[DS_HEADER];
        if (line[0] != 'H' || unhex(line + 2, h, DS_HEADER) < 0) continue;
        n++;
        uint16_t c = ds_crc(h, 39);
        if (h[39] != (uint8_t)c || h[40] != (uint8_t)(c >> 8)) { same = 0; printf("vector %d: %04x\n", n, c); }
        struct ds_header k;
        if (ds_header_unpack(h, &k, 1) < 0) same = 0;
        h[5] ^= 1;
        if (ds_header_unpack(h, &k, 1) == 0) same = 0;
    }
    if (f) fclose(f);
    CHECK(n == 200 && same, "MMDVMHost's header CRCs: %d", n);

    /* a header as this app sends it, and back */
    struct ds_header h, r;
    memset(&h, 0, sizeof h);
    ds_field(h.rpt2, 8, "XLX123", 'C');
    ds_field(h.rpt1, 8, "n0call", 'D');
    ds_field(h.ur, 8, "CQCQCQ", 0);
    ds_field(h.my, 8, "N0CALL", 0);
    ds_field(h.sfx, 4, "T48", 0);
    uint8_t b[DS_HEADER];
    ds_header_pack(&h, b);
    CHECK(!memcmp(b, "\0\0\0XLX123 CN0CALL DCQCQCQ  N0CALL  T48 ", 39), "the header's fields, upper case, modules in place");
    char want[90];
    snprintf(want, sizeof want, "H ");
    /* vector 1 of the oracle is this header: its CRC */
    f = fopen(argc > 1 ? argv[1] : "tests/dstar-vectors.txt", "r");
    uint8_t v[DS_HEADER] = {0};
    if (f && fgets(line, sizeof line, f)) unhex(line + 2, v, DS_HEADER);
    if (f) fclose(f);
    CHECK(!memcmp(b, v, DS_HEADER), "the same bytes and CRC as MMDVMHost makes");
    CHECK(ds_header_unpack(b, &r, 1) == 0 && !strcmp(r.my, "N0CALL  ") && !strcmp(r.rpt2, "XLX123 C") && !strcmp(r.sfx, "T48 "), "back");
    char t[16];
    ds_trim(t, r.my, 8);
    CHECK(!strcmp(t, "N0CALL"), "trimmed: %s", t);

    /* slow data: the sync in frame 0; filler scrambled is ircDDBGateway's NULL_SLOW_DATA */
    uint8_t s[DS_SLOW];
    ds_slow_put(0, "hello", s);
    CHECK(s[0] == 0x55 && s[1] == 0x2D && s[2] == 0x16, "the sync");
    ds_slow_put(9, "hello", s);
    CHECK(s[0] == 0x16 && s[1] == 0x29 && s[2] == 0xF5, "filler: %02x %02x %02x", s[0], s[1], s[2]);
    ds_slow_put(5, NULL, s);
    CHECK(s[0] == 0x16 && s[1] == 0x29 && s[2] == 0xF5, "no message: all filler");
    /* the message: 0x40 | block, then five characters, as SlowDataEncoder::setTextData */
    ds_slow_put(1, "ABCDEFGHIJKLMNOPQRST", s);
    CHECK((s[0] ^ 0x70) == 0x40 && (s[1] ^ 0x4F) == 'A' && (s[2] ^ 0x93) == 'B', "block 0's first half");
    ds_slow_put(8, "ABCDEFGHIJKLMNOPQRST", s);
    CHECK((s[0] ^ 0x70) == 'R' && (s[1] ^ 0x4F) == 'S' && (s[2] ^ 0x93) == 'T', "block 3's second half");
    ds_slow_put(7, "Short", s);
    CHECK((s[0] ^ 0x70) == 0x43 && (s[1] ^ 0x4F) == ' ' && (s[2] ^ 0x93) == ' ', "a short message padded with spaces");
    /* and read back over a superframe, from frame 0 */
    struct ds_slow_rx rx;
    ds_slow_reset(&rx);
    int whole = 0, at = -1;
    for (int i = 0; i < 2 * DS_SUPER; i++) {
        ds_slow_put(i % DS_SUPER, "T48 RadioHead test", s);
        if (ds_slow_add(&rx, i % DS_SUPER, s)) { whole++; at = i; }
    }
    CHECK(whole == 1 && at == 8 && !strcmp(rx.text, "T48 RadioHead test  "), "read back: %d at %d '%s'", whole, at, rx.text);

    /* DExtra, as xlxd reads it */
    uint8_t p[519];
    CHECK(ds_dextra_link(p, "N0CALL", 'D', 'C') == 11 && !memcmp(p, "N0CALL  DC\0", 11), "DExtra link");
    CHECK(ds_dextra_link(p, "N0CALL", 'D', ' ') == 11 && p[9] == ' ', "DExtra unlink: module a space");
    CHECK(ds_dextra_poll(p, "N0CALL") == 9 && !memcmp(p, "N0CALL  \0", 9), "DExtra keepalive");
    CHECK(ds_dextra_header(p, 0x1234, &h) == 56 && !memcmp(p, "DSVT\x10\0\0\0\x20\0\x01\x02", 12) && p[14] == 0x80 &&
          !memcmp(p + 15, b, DS_HEADER), "DExtra header");
    struct ds_frame fr;
    CHECK(ds_parse(DS_DEXTRA, p, 56, &fr) == 1 && fr.is_header && fr.stream == 0x1234 && !strcmp(fr.header.my, "N0CALL  "),
          "DExtra header read");
    p[20] ^= 1;
    CHECK(ds_parse(DS_DEXTRA, p, 56, &fr) == -1, "a header with a bad CRC is refused");
    uint8_t amb[DS_AMBE] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    ds_slow_put(3, "x", s);
    CHECK(ds_dextra_voice(p, 0x1234, 3, 0, amb, s) == 27 && p[4] == 0x20 && p[14] == 3 && !memcmp(p + 15, amb, 9) && !memcmp(p + 24, s, 3),
          "DExtra voice");
    CHECK(ds_parse(DS_DEXTRA, p, 27, &fr) == 1 && !fr.is_header && fr.seq == 3 && !fr.last && !memcmp(fr.ambe, amb, 9), "DExtra voice read");
    CHECK(ds_dextra_voice(p, 0x1234, 25, 1, amb, s) == 27 && p[14] == (4 | 0x40) && !memcmp(p + 15, ds_end_ambe, 9), "DExtra last frame");
    CHECK(ds_parse(DS_DEXTRA, p, 27, &fr) == 1 && fr.last && fr.seq == 4, "the last frame read");
    CHECK(ds_parse(DS_DEXTRA, (const uint8_t *)"XLX123  \0", 9, &fr) == 0, "a keepalive is not a frame");

    /* DCS, as xlxd reads it */
    CHECK(ds_dcs_link(p, "N0CALL", 'D', 'C', "DCS001") == 519 && !memcmp(p, "N0CALL  DC\0DCS001  ", 19) && p[19] == '<',
          "DCS link: 519 bytes with HTML");
    CHECK(ds_dcs_unlink(p, "N0CALL", 'D', "DCS001") == 19 && p[9] == ' ' && p[10] == 0, "DCS unlink");
    CHECK(ds_dcs_poll(p, "N0CALL", 'D', "DCS001", 'C') == 17 && !memcmp(p, "N0CALL D\0DCS001 C", 17), "DCS keepalive");
    CHECK(ds_dcs_voice(p, 0xBEEF, &h, 22, 0, 0x010203, amb, s, "Hello") == 100 && !memcmp(p, "0001", 4) && !memcmp(p + 4, b, 39) &&
          p[43] == 0xEF && p[44] == 0xBE && p[45] == 1 && p[58] == 3 && p[59] == 2 && p[60] == 1 && p[61] == 1 && p[63] == 0x21 &&
          !memcmp(p + 64, "Hello               ", 20), "DCS voice, header and text in it");
    CHECK(ds_parse(DS_DCS, p, 100, &fr) == 1 && fr.is_header && fr.stream == 0xBEEF && fr.seq == 1 && !strcmp(fr.text, "Hello") &&
          !strcmp(fr.header.rpt2, "XLX123 C"), "DCS voice read");
    CHECK(ds_dcs_voice(p, 0xBEEF, &h, 5, 1, 7, amb, s, "") == 100 && (p[45] & 0x40) && p[55] == 0x55, "DCS last frame");

    /* link answers: an ACK or NAK after the link's ten bytes */
    memcpy(p, "N0CALL  DCACK\0", 14);
    CHECK(ds_link_answer(p, 14) == 1, "ACK");
    memcpy(p + 10, "NAK", 3);
    CHECK(ds_link_answer(p, 14) == -1, "NAK");
    CHECK(ds_link_answer(p, 9) == 0, "a keepalive is neither");

    printf("test_dstar: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
