// SPDX-License-Identifier: AGPL-3.0-or-later
/* onvif.c's parts on their own (make test-onvif): SHA-1 against FIPS 180's
 * examples, the WS-Security login digest,
 * and a Reolink doorbell's own answers (tests/alerts, pull-reolink.xml and time-reolink.xml, the
 * camera's address and our login taken out): which events changed, and its
 * clock. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../camcfg.h"
#include "../onvif.h"
#include "../wsd.h"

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
    char x[41], d[29];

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

    /* the profile for the whole screen: the smallest H.264 at least 320 wide */
    char tok[64];
    int w = 0, ht = 0;
    const char *reolink = "<trt:GetProfilesResponse><trt:Profiles token=\"000\" fixed=\"true\"><tt:VideoEncoderConfiguration token=\"000\">"
        "<tt:Encoding>H264</tt:Encoding><tt:Resolution><tt:Width>2560</tt:Width><tt:Height>1920</tt:Height></tt:Resolution>"
        "</tt:VideoEncoderConfiguration></trt:Profiles><trt:Profiles token=\"001\" fixed=\"true\"><tt:VideoEncoderConfiguration token=\"001\">"
        "<tt:Encoding>H264</tt:Encoding><tt:Resolution><tt:Width>640</tt:Width><tt:Height>480</tt:Height></tt:Resolution>"
        "</tt:VideoEncoderConfiguration></trt:Profiles></trt:GetProfilesResponse>";
    CHECK(onvif_parse_profiles(reolink, tok, sizeof tok, &w, &ht) == 0 && !strcmp(tok, "001") && w == 640 && ht == 480,
          "the doorbell's sub stream: %s %dx%d", tok, w, ht);
    const char *three = "<Profiles token=\"a\"><VideoEncoderConfiguration><Encoding>H264</Encoding><Width>1280</Width><Height>720</Height>"
        "</VideoEncoderConfiguration></Profiles><Profiles token=\"b\"><VideoEncoderConfiguration><Encoding>H264</Encoding><Width>160</Width>"
        "<Height>90</Height></VideoEncoderConfiguration></Profiles><Profiles token=\"c\"><VideoEncoderConfiguration><Encoding>JPEG</Encoding>"
        "<Width>640</Width><Height>360</Height></VideoEncoderConfiguration></Profiles>";
    CHECK(onvif_parse_profiles(three, tok, sizeof tok, &w, &ht) == 0 && !strcmp(tok, "a"), "not too small, not MJPEG: %s", tok);
    CHECK(onvif_parse_profiles("<Profiles token=\"x\"><VideoEncoderConfiguration><Encoding>JPEG</Encoding></VideoEncoderConfiguration>"
                               "</Profiles>", tok, sizeof tok, &w, &ht) == -1, "no H.264, none");

    /* WS-Discovery: a camera's answer, and a recorder's left out */
    struct found_cam f;
    const char *cam = "<d:ProbeMatches><d:ProbeMatch><d:Types>tds:Device tdn:NetworkVideoTransmitter</d:Types><d:Scopes> "
        "onvif://www.onvif.org/type/video_encoder onvif://www.onvif.org/name/Front%20door onvif://www.onvif.org/hardware/RLC-840A "
        "onvif://www.onvif.org/name/Front%20door</d:Scopes><d:XAddrs>http://10.0.0.5:8000/onvif/device_service "
        "http://[fe80::1]:8000/onvif/device_service</d:XAddrs></d:ProbeMatch></d:ProbeMatches>";
    CHECK(wsd_parse(cam, &f) == 0 && !strcmp(f.host, "10.0.0.5") && !strcmp(f.onvif, "http://10.0.0.5:8000/onvif/device_service") &&
          !strcmp(f.name, "Front door") && !strcmp(f.model, "RLC-840A"), "a camera: %s %s '%s' %s", f.host, f.onvif, f.name, f.model);
    const char *nvr = "<d:ProbeMatch><d:Types>tdn:NetworkVideoTransmitter</d:Types><d:Scopes>onvif://www.onvif.org/hardware/RLN8-410"
        "</d:Scopes><d:XAddrs>http://10.0.0.6:8000/onvif/device_service</d:XAddrs></d:ProbeMatch>";
    CHECK(wsd_parse(nvr, &f) == -1, "an NVR, left out");
    const char *generic = "<d:ProbeMatch><d:Types>tdn:NetworkVideoTransmitter</d:Types><d:Scopes>onvif://www.onvif.org/name/IPC-BO "
        "onvif://www.onvif.org/hardware/RLC-520A</d:Scopes><d:XAddrs>http://10.0.0.8:8000/onvif/device_service</d:XAddrs></d:ProbeMatch>";
    CHECK(wsd_parse(generic, &f) == 0 && !f.name[0] && !strcmp(f.model, "RLC-520A"), "a name every Reolink gives, dropped: '%s'", f.name);
    CHECK(wsd_parse("<d:ProbeMatch><d:Types>tdn:Printer</d:Types><d:XAddrs>http://10.0.0.7/</d:XAddrs></d:ProbeMatch>", &f) == -1, "not a camera");

    /* the login in an address */
    struct camcfg cc;
    char out[400];
    memset(&cc, 0, sizeof cc);
    snprintf(cc.user, sizeof cc.user, "admin");
    snprintf(cc.pass, sizeof cc.pass, "p@ss w:rd&");
    camcfg_with_login(&cc, "rtsp://10.0.0.5:554/Preview_01_sub", 0, out, sizeof out);
    CHECK(!strcmp(out, "rtsp://admin:p%40ss%20w%3Ard%26@10.0.0.5:554/Preview_01_sub"), "escaped, in the address: %s", out);
    camcfg_with_login(&cc, "https://10.0.0.5/cgi-bin/api.cgi?cmd=Snap&channel=0", 1, out, sizeof out);
    CHECK(!strcmp(out, "https://10.0.0.5/cgi-bin/api.cgi?cmd=Snap&channel=0&user=admin&password=p%40ss%20w%3Ard%26"), "in the query: %s", out);
    camcfg_with_login(&cc, "http://bob:x@10.0.0.5/snap.jpg", 0, out, sizeof out);
    CHECK(!strcmp(out, "http://bob:x@10.0.0.5/snap.jpg"), "one of its own, kept: %s", out);
    camcfg_with_login(&cc, "file:///tmp/a.jpg", 0, out, sizeof out);
    CHECK(!strcmp(out, "file:///tmp/a.jpg"), "a file: %s", out);

    /* the two files, as one list */
    char tmpd[] = "/tmp/test-camcfg-XXXXXX", p1[300], p2[300];
    if (mkdtemp(tmpd)) {
        snprintf(p1, sizeof p1, "%s/cameras.json", tmpd);
        snprintf(p2, sizeof p2, "%s/found.json", tmpd);
        FILE *fp = fopen(p1, "w");
        fputs("{\"version\":1,\"scan\":2,\"cameras\":[{\"name\":\"\",\"address\":\" 10.0.0.5 \",\"username\":\"admin\",\"password\":\" s \","
              "\"tiles\":false,\"alerts\":[\"visitor\",\"motion\"],\"urgent\":[\"visitor\"],\"stream\":\"rtsp://mine/x\"},{},"
              "{\"address\":\"10.0.0.9\",\"username\":\"admin\"}]}", fp);
        fclose(fp);
        fp = fopen(p2, "w");
        fputs("{\"version\":1,\"scan\":1,\"scanned\":5,\"found\":[{\"host\":\"10.0.0.5\",\"onvif\":\"http://10.0.0.5:8000/onvif/device_service\","
              "\"name\":\"Front door\",\"model\":\"RLC-840A\"}],\"cameras\":[{\"address\":\"10.0.0.5\",\"username\":\"admin\",\"ok\":true,"
              "\"name\":\"Front door\",\"maker\":\"Reolink\",\"onvif\":\"http://10.0.0.5:8000/onvif/device_service\",\"picture\":"
              "\"https://10.0.0.5/cgi-bin/api.cgi?cmd=Snap&channel=0\",\"picture_login\":\"query\",\"stream\":\"rtsp://10.0.0.5/sub\"},"
              "{\"address\":\"10.0.0.9\",\"username\":\"admin\",\"ok\":false,\"error\":\"No ONVIF at 10.0.0.9\"}]}", fp);
        fclose(fp);
        struct camcfg_all all;
        CHECK(camcfg_load(tmpd, &all) == 0 && all.n == 2, "two cameras, the empty one skipped: %d", all.n);
        struct camcfg *a = &all.cam[0], *b = &all.cam[1];
        CHECK(a->num == 1 && b->num == 3, "numbered by their place: %d %d", a->num, b->num);
        CHECK(!strcmp(a->address, "10.0.0.5") && !strcmp(a->pass, " s "), "spaces trimmed, not from the password: '%s' '%s'", a->address, a->pass);
        CHECK(!a->tiles && !strcmp(a->alerts, "visitor, motion") && !strcmp(a->urgent, "visitor"), "tiles %d, %s / %s", a->tiles, a->alerts, a->urgent);
        CHECK(a->found == 1 && a->picture_query && !strcmp(a->picture, "https://10.0.0.5/cgi-bin/api.cgi?cmd=Snap&channel=0"), "found: %s", a->picture);
        CHECK(!strcmp(a->stream, "rtsp://mine/x"), "the owner's stream, not the one found: %s", a->stream);
        CHECK(!strcmp(a->shown_name, "Front door"), "the name found: %s", a->shown_name);
        CHECK(b->found == -1 && !strcmp(b->error, "No ONVIF at 10.0.0.9") && !strcmp(b->shown_name, "Camera 3"), "not found: %s, %s", b->error, b->shown_name);
        CHECK(all.scan == 2 && all.found_scan == 1 && all.nfound == 1 && all.scanned == 5, "scan %d/%d, %d found", all.scan, all.found_scan, all.nfound);
        CHECK(camcfg_save_found(tmpd, &all) == 0, "found.json written");
        struct camcfg_all again;
        camcfg_load(tmpd, &again);
        CHECK(again.cam[0].found == 1 && again.cam[0].picture_query && !strcmp(again.cam[0].f_stream, "rtsp://10.0.0.5/sub") &&
              again.cam[1].found == -1 && again.nfound == 1 && !strcmp(again.found[0].name, "Front door"), "and read back the same");
        char *fj = slurp(tmpd, "found.json");
        CHECK(fj && !strstr(fj, " s "), "no password in it");
        free(fj);
        unlink(p1), unlink(p2), rmdir(tmpd);
    }
    printf("test_onvif: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
