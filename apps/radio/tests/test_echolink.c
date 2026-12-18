// SPDX-License-Identifier: AGPL-3.0-or-later
/* EchoLink's packets and messages (echolink.c), against the layouts in
 * MicroLink's notes (docs/el_supplement.md: RTCP SDES and BYE, the RTP audio
 * packet, oNDATA, the "V" answer) and the login svxlink's echolib sends; and
 * GSM 06.10 from libgsm, as RFC 3551 packs it. Run by make check (test-echolink). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../echolink.h"
#include "gsm.h"

static int checks, failed;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int get16(const uint8_t *p) { return p[0] << 8 | p[1]; }

int main(void)
{
    uint8_t b[600];
    struct el_peer who;

    /* RTCP SDES: header C0 C9 00 01, SSRC; E1 CA, length (total - 12) / 4, SSRC; the items;
     * zeros to a 4-byte boundary; then 00 00 00 04 */
    int n = el_sdes_pack(b, sizeof b, "N0CALL", "Test Op", 0x01020304, "T48 Radio");
    CHECK(n > 0 && n % 4 == 0, "a whole number of words: %d", n);
    CHECK(b[0] == 0xC0 && b[1] == 0xC9 && get16(b + 2) == 1 && b[4] == 1 && b[7] == 4, "the RTCP header");
    CHECK(b[8] == 0xE1 && b[9] == 0xCA && get16(b + 10) == (n - 12) / 4 && b[12] == 1 && b[15] == 4, "the SDES header: length %d", get16(b + 10));
    CHECK(!memcmp(b + n - 4, "\0\0\0\4", 4), "ended by the RTCP padding");
    CHECK(b[16] == 1 && b[17] == 8 && !memcmp(b + 18, "CALLSIGN", 8), "item 1, CALLSIGN");
    CHECK(b[26] == 2 && b[27] == 15 + 7 && !memcmp(b + 28, "N0CALL         Test Op", 22), "item 2, the callsign in 15 columns and the name");
    CHECK(memmem(b, (size_t)n, "\x04\x08" "01020304", 10) != NULL, "item 4, the SSRC in hex");
    CHECK(memmem(b, (size_t)n, "\x08\x06\x01P5198", 8) != NULL && memmem(b, (size_t)n, "\x08\x03\x01" "D0", 5) != NULL, "the two item 8s");
    CHECK(el_rtcp_parse(b, n, &who) == EL_RTCP_SDES && !strcmp(who.callsign, "N0CALL") && !strcmp(who.name, "Test Op") && !who.note[0],
          "read back: %s, %s", who.callsign, who.name);
    n = el_sdes_pack(b, sizeof b, "N0CALL-LONGNAME", "X", 0, "v");
    CHECK(n > 0 && el_rtcp_parse(b, n, &who) == EL_RTCP_SDES && !strcmp(who.callsign, "N0CALL-LONGNAME") && !strcmp(who.name, "X"),
          "a 15-character callsign still has a space before the name: %s, %s", who.callsign, who.name);
    CHECK(el_sdes_pack(b, 40, "N0CALL", "Test Op", 0, "v") < 0, "too small a buffer");

    /* the ECHOTEST station's own SDES, as the notes give it */
    static const uint8_t echotest[] = {
        0xC0, 0xC9, 0x00, 0x01, 0x00, 0x00, 0x27, 0x0F, 0xE1, 0xCA, 0x00, 0x10, 0x00, 0x00, 0x27, 0x0F,
        1, 8, 'C', 'A', 'L', 'L', 'S', 'I', 'G', 'N',
        2, 20, '*', 'E', 'C', 'H', 'O', 'T', 'E', 'S', 'T', '*', ' ', ' ', '(', 'C', 'o', 'n', 'f', ' ', ' ', ')',
        3, 8, 'C', 'A', 'L', 'L', 'S', 'I', 'G', 'N',
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4};
    CHECK(el_rtcp_parse(echotest, (int)sizeof echotest, &who) == EL_RTCP_SDES && !strcmp(who.callsign, "*ECHOTEST*") &&
          !strcmp(who.name, "(Conf  )"), "ECHOTEST's: %s, %s", who.callsign, who.name);

    /* OPEN, to the addressing server: item 1 our callsign, 3 the node's address, 5 OPEN */
    n = el_open_pack(b, sizeof b, "N0CALL", "192.0.2.7");
    CHECK(n > 0 && n % 4 == 0 && get16(b + 10) == (n - 12) / 4, "OPEN is whole");
    CHECK(memmem(b, (size_t)n, "\x01\x06N0CALL\x02\x00\x03\x09" "192.0.2.7\x04\x00\x05\x04OPEN\x06\x00", 31) != NULL, "OPEN's items");
    CHECK(el_rtcp_parse(b, n, &who) == EL_RTCP_SDES && !strcmp(who.callsign, "N0CALL") && !strcmp(who.note, "OPEN"), "read back as OPEN");

    /* BYE: E1 CB 00 04, SSRC, then "jan2002" with its length, padded with 00 00 00 04 */
    static const uint8_t bye[28] = {0xC0, 0xC9, 0x00, 0x01, 0, 0, 0, 0, 0xE1, 0xCB, 0x00, 0x04, 0, 0, 0, 0,
                                    7, 'j', 'a', 'n', '2', '0', '0', '2', 0, 0, 0, 4};
    CHECK(el_bye_pack(b, 0) == 28 && !memcmp(b, bye, 28), "BYE as the EchoLink client sends it");
    CHECK(el_rtcp_parse(bye, 28, &who) == EL_RTCP_BYE, "read as BYE");
    CHECK(el_rtcp_parse(bye, 10, &who) == EL_RTCP_BAD, "too short");
    uint8_t lie[28];
    memcpy(lie, bye, 28);
    lie[27] = 40;
    CHECK(el_rtcp_parse(lie, 28, &who) == EL_RTCP_BAD, "padding longer than the packet");
    uint8_t cut[32];
    n = el_sdes_pack(b, sizeof b, "N0CALL", "Test Op", 0, "v");
    memcpy(cut, b, 32);
    cut[31] = 1;
    CHECK(el_rtcp_parse(cut, 32, &who) == EL_RTCP_BAD, "an item running past the end");

    /* audio: C0 03, sequence, timestamp 0, SSRC, four 33-byte frames */
    uint8_t g[EL_FRAMES][EL_GSM_BYTES], g2[EL_FRAMES][EL_GSM_BYTES];
    for (int i = 0; i < EL_FRAMES; i++) for (int k = 0; k < EL_GSM_BYTES; k++) g[i][k] = (uint8_t)(i * 40 + k);
    CHECK(el_audio_pack(b, 0x1234, 0xAABBCCDD, (const uint8_t (*)[EL_GSM_BYTES])g) == 144, "144 bytes");
    CHECK(b[0] == 0xC0 && b[1] == 0x03 && b[2] == 0x12 && b[3] == 0x34 && !memcmp(b + 4, "\0\0\0\0\xAA\xBB\xCC\xDD", 8) && b[12] == 0 && b[45] == 40,
          "the header and the frames in order");
    uint16_t seq;
    uint32_t ssrc;
    CHECK(el_audio_unpack(b, 144, &seq, &ssrc, g2) == 0 && seq == 0x1234 && ssrc == 0xAABBCCDD && !memcmp(g, g2, sizeof g), "read back");
    CHECK(el_audio_unpack(b, 143, &seq, &ssrc, g2) < 0, "143 bytes is not audio");
    b[1] = 0x08;
    CHECK(el_audio_unpack(b, 144, &seq, &ssrc, g2) < 0, "payload type 8 is not GSM");

    /* oNDATA: station information (\r first), or chat; the SSRC after the NUL */
    char t[EL_TEXT_MAX];
    n = el_info_pack(b, sizeof b, "\rN0CALL\rTest Op\r", 0x01020304);
    CHECK(n == 6 + 16 + 1 + 4 && !memcmp(b, "oNDATA\rN0CALL\r", 14) && b[22] == 0 && b[26] == 4, "information, then NUL and SSRC");
    CHECK(el_text_parse(b, n, t, sizeof t) == EL_TEXT_INFO && !strcmp(t, "N0CALL\nTest Op"), "read as information: [%s]", t);
    n = el_info_pack(b, sizeof b, "CONF *ECHOTEST*\rWelcome\r", 0);
    CHECK(el_text_parse(b, n, t, sizeof t) == EL_TEXT_INFO && !strcmp(t, "CONF *ECHOTEST*\nWelcome"), "CONF is information: [%s]", t);
    n = el_info_pack(b, sizeof b, "N0TST>hello there\r", 0);
    CHECK(el_text_parse(b, n, t, sizeof t) == EL_TEXT_CHAT && !strcmp(t, "N0TST>hello there"), "chat: [%s]", t);
    CHECK(el_text_parse((const uint8_t *)"oNDATA", 6, t, sizeof t) == EL_TEXT_CHAT && !t[0], "empty");
    CHECK(el_text_parse((const uint8_t *)"hello!", 6, t, sizeof t) == EL_TEXT_NONE, "not oNDATA");
    CHECK(el_text_parse((const uint8_t *)"oNDATA\rA\x01" "B", 10, t, sizeof t) == EL_TEXT_INFO && !strcmp(t, "A?B"), "control characters shown as ?");

    /* the login, as svxlink's echolib sends it */
    char s[256];
    n = el_login_pack(s, sizeof s, "n0call", "pw", "ONLINE", "12:34", "Somewhere");
    CHECK(n > 0 && !strcmp(s, "lN0CALL\xac\xacpw\rONLINE3.38(12:34)\rSomewhere\r"), "ONLINE, the callsign upper case: [%s]", s);
    el_login_pack(s, sizeof s, "N0CALL", "pw", "BUSY", "01:02", "Here");
    CHECK(!strcmp(s, "lN0CALL\xac\xacpw\rBUSY3.40(01:02)\rHere\r"), "BUSY");
    el_login_pack(s, sizeof s, "N0CALL", "pw", "OFF", "01:02", "Here");
    CHECK(!strcmp(s, "lN0CALL\xac\xacpw\rOFF-V3.40\rHere\r"), "OFF");
    el_login_pack(s, sizeof s, "N0CALL", "pw", "BUSY", "01:02", "A location much longer than thirty characters");
    CHECK(strstr(s, "\rA location much longer than th\r") != NULL, "the location cut to 30");
    CHECK(el_login_pack(s, 10, "N0CALL", "pw", "BUSY", "01:02", "Here") < 0, "too small a buffer");

    /* the answer to V */
    char ip[32];
    int node = 0;
    const char *ans = "KD0PGV-L\nSomewhere, MN [ON 14:08]\n123456\n72.206.115.254\n";
    CHECK(el_lookup_parse(ans, (int)strlen(ans), ip, sizeof ip, &node) == 1 && !strcmp(ip, "72.206.115.254") && node == 123456, "found: %s %d", ip, node);
    ans = "*ECHOTEST*\r\nConference [ON 00:01]\r\n9999\r\n192.0.2.1\r\n";
    CHECK(el_lookup_parse(ans, (int)strlen(ans), ip, sizeof ip, &node) == 1 && !strcmp(ip, "192.0.2.1") && node == 9999, "with \\r\\n: %s %d", ip, node);
    CHECK(el_lookup_parse("0", 1, ip, sizeof ip, &node) == 0, "not logged in");
    CHECK(el_lookup_parse("0\n", 2, ip, sizeof ip, &node) == 0, "not logged in, with a line end");
    ans = "X\nY\n1\nnot an address\n";
    CHECK(el_lookup_parse(ans, (int)strlen(ans), ip, sizeof ip, &node) < 0, "a bad address");
    CHECK(el_lookup_parse("X\nY\n", 4, ip, sizeof ip, &node) < 0, "cut short");

    /* GSM 06.10, RFC 3551's packing: 0xD in the top of each frame's first byte; a tone back as a tone */
    gsm enc = gsm_create(), dec = gsm_create();
    gsm_signal pcm[EL_SAMPLES], back[EL_SAMPLES];
    gsm_byte f[EL_GSM_BYTES];
    double ein = 0, eout = 0;
    for (int k = 0; k < 25; k++) {
        for (int i = 0; i < EL_SAMPLES; i++) pcm[i] = (gsm_signal)(8000 * sin(2 * M_PI * 440 * (k * EL_SAMPLES + i) / 8000.0));
        gsm_encode(enc, pcm, f);
        CHECK((f[0] >> 4) == 0xD, "frame %d marked 0xD: %02x", k, f[0]);
        CHECK(gsm_decode(dec, f, back) == 0, "frame %d decodes", k);
        if (k >= 5) for (int i = 0; i < EL_SAMPLES; i++) { ein += (double)pcm[i] * pcm[i]; eout += (double)back[i] * back[i]; }
    }
    CHECK(eout > ein / 4 && eout < ein * 4, "a 440 Hz tone comes back about as loud: %.2f", eout / ein);
    f[0] = 0x00;
    CHECK(gsm_decode(dec, f, back) < 0, "a frame not marked 0xD is refused");
    gsm_destroy(enc);
    gsm_destroy(dec);

    printf("test_echolink: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
