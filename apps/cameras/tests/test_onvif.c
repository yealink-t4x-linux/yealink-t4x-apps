// SPDX-License-Identifier: AGPL-3.0-or-later
/* onvif.c's parts on their own (make test-onvif): SHA-1 against FIPS 180's
 * examples, the WS-Security login digest, the address from a stream URL,
 * and a Reolink doorbell's own answers (tests/alerts, pull-reolink.xml and time-reolink.xml, the
 * camera's address and our login taken out): which events changed, and its
 * clock. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../onvif.h"

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void hex(const unsigned char *b, int n, char *out)
{
    for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]);
}

static char *slurp(const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    if (b) b[n] = 0;
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/alerts";
    unsigned char h[20];
    char x[41], d[29], url[256];

    onvif_sha1((const unsigned char *)"abc", 3, h);
    hex(h, 20, x);
    CHECK(!strcmp(x, "a9993e364706816aba3e25717850c26c9cd0d89d"), "SHA-1 abc: %s", x);
    onvif_sha1((const unsigned char *)"", 0, h);
    hex(h, 20, x);
    CHECK(!strcmp(x, "da39a3ee5e6b4b0d3255bfef95601890afd80709"), "SHA-1 of nothing: %s", x);
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";   /* 56 bytes: the padding takes a second block */
    onvif_sha1((const unsigned char *)two, strlen(two), h);
    hex(h, 20, x);
    CHECK(!strcmp(x, "84983e441c3bd26ebaae4aa1f95129e5e54670f1"), "SHA-1 of two blocks: %s", x);

    unsigned char nonce[16];
    for (int i = 0; i < 16; i++) nonce[i] = (unsigned char)i;
    onvif_digest(nonce, 16, "2026-12-19T10:30:36Z", "secret", d);
    CHECK(!strcmp(d, "+NOdgltXPGm/5o+8QMoO66KTBd0="), "the login digest: %s", d);

    CHECK(onvif_url("", "rtsp://admin:pa%40ss@192.0.2.10:554/Preview_01_sub", url, sizeof url) == 0 &&
          !strcmp(url, "http://admin:pa%40ss@192.0.2.10:8000/onvif/device_service"), "from the stream URL: %s", url);
    CHECK(onvif_url("", "rtsp://192.0.2.11/live", url, sizeof url) == 0 && !strcmp(url, "http://192.0.2.11:8000/onvif/device_service"),
          "no login: %s", url);
    CHECK(onvif_url(" http://u:p@cam:80/onvif/device_service", "rtsp://x/y", url, sizeof url) == 0 &&
          !strcmp(url, "http://u:p@cam:80/onvif/device_service"), "the owner's own address first: %s", url);
    CHECK(onvif_url("", "", url, sizeof url) < 0 && onvif_url("ftp://x", "", url, sizeof url) < 0, "nothing to go on");

    char k[24];
    onvif_kind("RuleEngine/MyRuleDetector/Visitor", k, sizeof k);
    CHECK(!strcmp(k, "visitor"), "the doorbell: %s", k);
    onvif_kind("RuleEngine/CellMotionDetector/Motion", k, sizeof k);
    CHECK(!strcmp(k, "motion"), "motion: %s", k);
    onvif_kind("VideoSource/MotionAlarm", k, sizeof k);
    CHECK(!strcmp(k, "motion"), "the older motion: %s", k);
    onvif_kind("RuleEngine/LineDetector/Crossed", k, sizeof k);
    CHECK(!strcmp(k, "crossed"), "another make's: %s", k);

    char *pull = slurp(dir, "pull-reolink.xml"), *tm = slurp(dir, "time-reolink.xml");
    CHECK(pull && tm, "the doorbell's answers");
    if (pull) {
        struct onvif_event ev[16];
        int n = onvif_parse_events(pull, ev, 16);
        /* eight states first reported (Initialized, skipped) and two changed: the doorbell pressed, and a vehicle gone */
        CHECK(n == 2, "two changes, not the first reports: %d", n);
        CHECK(n >= 1 && !strcmp(ev[0].kind, "vehicle") && ev[0].on == 0, "a vehicle gone: %s %d", n ? ev[0].kind : "", n ? ev[0].on : -1);
        CHECK(n >= 2 && !strcmp(ev[1].kind, "visitor") && ev[1].on == 1, "the doorbell pressed: %s %d", n > 1 ? ev[1].kind : "", n > 1 ? ev[1].on : -1);
        CHECK(onvif_parse_events(pull, ev, 1) == 1, "no more than asked for");
        CHECK(onvif_parse_events("<a><b/></a>", ev, 16) == 0, "nothing in something else");
    }
    if (tm) CHECK(onvif_parse_time(tm) == 1797676236LL, "its clock (UTC, not local): %lld", onvif_parse_time(tm));
    CHECK(onvif_parse_time("<x/>") == -1, "no clock in something else");
    free(pull);
    free(tm);
    printf("test_onvif: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
