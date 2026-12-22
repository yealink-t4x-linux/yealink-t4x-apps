// SPDX-License-Identifier: AGPL-3.0-or-later
/* M17 addresses and stream packets (m17.c) against the M17 specification's
 * own examples: the CRC test vectors (Part I, CRC), the address of AB1CD
 * (Part I, Callsign Encoding), the address space's ends, and the 54-byte
 * stream packet (Part II). Run by make check (test-m17). */
#include <stdio.h>
#include <string.h>
#include "../m17.h"

static int checks, failed;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static unsigned long long addr(const uint8_t a[6])
{
    unsigned long long v = 0;
    for (int i = 0; i < 6; i++) v = v << 8 | a[i];
    return v;
}

int main(void)
{
    /* Part I, CRC Test Vectors */
    uint8_t all[256];
    for (int i = 0; i < 256; i++) all[i] = (uint8_t)i;
    CHECK(m17_crc((const uint8_t *)"", 0) == 0xFFFF, "empty: %04x", m17_crc((const uint8_t *)"", 0));
    CHECK(m17_crc((const uint8_t *)"A", 1) == 0x206E, "A: %04x", m17_crc((const uint8_t *)"A", 1));
    CHECK(m17_crc((const uint8_t *)"123456789", 9) == 0x772B, "123456789: %04x", m17_crc((const uint8_t *)"123456789", 9));
    CHECK(m17_crc(all, 256) == 0x1C31, "0 to 255: %04x", m17_crc(all, 256));

    /* Part I, Callsign Encoding: AB1CD is 0x9fdd51 */
    uint8_t a[6];
    char text[16];
    CHECK(m17_addr_encode("AB1CD", a) == 0 && addr(a) == 0x9fdd51ULL, "AB1CD: %llx", addr(a));
    m17_addr_decode(a, text);
    CHECK(!strcmp(text, "AB1CD"), "AB1CD back: %s", text);
    CHECK(m17_addr_encode("ab1cd", a) == 0 && addr(a) == 0x9fdd51ULL, "lower case is upper");
    CHECK(m17_addr_encode("AB1CD    ", a) == 0 && addr(a) == 0x9fdd51ULL, "trailing spaces change nothing");
    /* the last standard address, nine dots: 40^9 - 1 */
    CHECK(m17_addr_encode(".........", a) == 0 && addr(a) == 0xEE6B27FFFFFFULL, "nine dots: %llx", addr(a));
    CHECK(m17_addr_encode("N0CALL", a) == 0, "N0CALL");
    m17_addr_decode(a, text);
    CHECK(!strcmp(text, "N0CALL"), "N0CALL back: %s", text);
    CHECK(m17_addr_encode("M17-TST Z", a) == 0, "a reflector module");
    m17_addr_decode(a, text);
    CHECK(!strcmp(text, "M17-TST Z"), "with its space: %s", text);
    /* BROADCAST */
    CHECK(m17_addr_encode("ALL", a) == 0 && addr(a) == 0xFFFFFFFFFFFFULL && m17_addr_is_broadcast(a), "ALL is BROADCAST");
    CHECK(m17_addr_encode("@ALL", a) == 0 && m17_addr_is_broadcast(a), "@ALL is BROADCAST");
    m17_addr_decode(a, text);
    CHECK(!strcmp(text, "ALL"), "BROADCAST shown: %s", text);
    /* refused */
    CHECK(m17_addr_encode("", a) < 0, "empty");
    CHECK(m17_addr_encode("   ", a) < 0, "spaces only: the reserved address");
    CHECK(m17_addr_encode("ABCDEFGHIJ", a) < 0, "ten characters");
    CHECK(m17_addr_encode("N0CALL!", a) < 0, "a character M17 has not got");
    CHECK(m17_addr_encode("#", a) < 0, "'#' alone");
    CHECK(m17_addr_encode("#ABCDEFGHI", a) < 0, "'#' and nine more");
    CHECK(m17_addr_encode("A#B", a) < 0, "'#' only first");
    /* the extended range, as mrefd's callsign.cpp: 40^9 and the rest */
    CHECK(m17_addr_encode("#PARROT", a) == 0 && addr(a) == 0xee6ba46df4b8ULL, "#PARROT: %llx", addr(a));
    m17_addr_decode(a, text);
    CHECK(!strcmp(text, "#PARROT"), "#PARROT back: %s", text);
    CHECK(m17_addr_encode("#parrot", a) == 0 && addr(a) == 0xee6ba46df4b8ULL, "#parrot is upper");
    CHECK(m17_addr_encode("PARROT", a) == 0 && addr(a) != 0xee6ba46df4b8ULL, "PARROT is not #PARROT");
    CHECK(m17_addr_encode("#........", a) == 0 && addr(a) == 0xF46108FFFFFFULL, "the last: %llx", addr(a));
    m17_addr_decode(a, text);
    CHECK(!strcmp(text, "#........"), "the last back: %s", text);
    /* reserved: no text form */
    memcpy(a, "\xF4\x61\x09\x00\x00\x00", 6);   /* one past the last */
    m17_addr_decode(a, text);
    CHECK(text[0] == '?', "past the extended range: %s", text);
    memset(a, 0, 6);
    m17_addr_decode(a, text);
    CHECK(text[0] == '?', "the reserved address: %s", text);

    /* Part II, Stream Mode Packets */
    struct m17_stream s, r;
    uint8_t p[M17_PKT_LEN + 1];
    memset(&s, 0, sizeof s);
    s.sid = 0xBEEF;
    m17_addr_encode("ALL", s.dst);
    m17_addr_encode("N0CALL", s.src);
    s.type = M17_TYPE(5);
    s.fn = 7 | M17_FN_LAST;
    for (int i = 0; i < M17_PAYLOAD; i++) s.payload[i] = (uint8_t)(i * 17);
    m17_stream_pack(&s, p);
    CHECK(!memcmp(p, "M17 ", 4) && p[4] == 0xBE && p[5] == 0xEF, "magic and stream id");
    CHECK(p[18] == 0x02 && p[19] == 0x85, "TYPE: stream, voice, CAN 5 is 0x0285: %02x%02x", p[18], p[19]);
    CHECK(p[34] == 0x80 && p[35] == 7, "frame number, the last");
    CHECK(m17_crc(p, M17_PKT_LEN) == 0, "the CRC over the whole packet is 0");
    CHECK(m17_stream_unpack(p, M17_PKT_LEN, &r) == 0 && r.sid == s.sid && r.type == s.type && r.fn == s.fn &&
          !memcmp(r.payload, s.payload, M17_PAYLOAD) && !memcmp(r.src, s.src, 6) && M17_TYPE_CAN(r.type) == 5, "unpacked the same");
    p[M17_PKT_LEN] = 'A';
    CHECK(m17_stream_unpack(p, M17_PKT_LEN + 1, &r) == 0, "55 bytes, as between reflectors");
    p[40] ^= 1;
    CHECK(m17_stream_unpack(p, M17_PKT_LEN, &r) < 0, "one bit wrong: refused");
    CHECK(m17_stream_unpack(p, 30, &r) < 0, "too short");

    printf("test_m17: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
