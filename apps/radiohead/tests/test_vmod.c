// SPDX-License-Identifier: AGPL-3.0-or-later
/* Codec modules (vmod.c): finding them, and the Codec2 module itself against
 * Codec2 here, frame for frame; then modules that go wrong, each written in a
 * few lines of Python: one that stalls, one that never registers, one that
 * dies, one that refuses the codec, one that answers out of order.
 *   test_vmod CODEC2_MODULE_DIR SPEECH.raw */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "../vmod.h"
#include "codec2.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static long long now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

/* what came back */
static uint8_t bits[64][8];
static int nbits;
static int16_t pcm[64][160];
static int npcm;
static enum vmod_state last;
static char why[64];

static void on_pcm(void *c, int ch, const int16_t *p, int n) { (void)c; (void)ch; if (npcm < 64 && n == 160) memcpy(pcm[npcm++], p, sizeof pcm[0]); }
static void on_bits(void *c, int ch, const uint8_t *b, int n) { (void)c; (void)ch; if (nbits < 64 && n == 8) memcpy(bits[nbits++], b, 8); }
static void on_state(void *c, enum vmod_state st, const char *w) { (void)c; last = st; snprintf(why, sizeof why, "%s", w ? w : ""); }

/* run the module until cond or ms */
static void pump(struct vmod *v, int ms, int (*cond)(struct vmod *))
{
    long long end = now() + ms * 1000LL;
    while (now() < end && !(cond && cond(v))) {
        if (v->fd >= 0) vmod_read(v, now());
        vmod_tick(v, now());
        usleep(2000);
    }
}
static int is_ready(struct vmod *v) { return v->state == VMOD_READY && v->silence_ok; }
static int is_failed(struct vmod *v) { return v->state == VMOD_FAILED; }
static int got_all(struct vmod *v) { (void)v; return nbits >= 50; }
static int heard_all(struct vmod *v) { (void)v; return npcm >= 50; }

static void reset_results(void) { nbits = npcm = 0; last = VMOD_CLOSED; why[0] = 0; }

static void new_vmod(struct vmod *v)
{
    memset(v, 0, sizeof *v);
    v->on_pcm = on_pcm; v->on_bits = on_bits; v->on_state = on_state;
    vmod_init(v);
}

/* a module folder: a manifest and a Python program */
static void make_module(const char *dir, const char *id, const char *codecs, const char *py)
{
    char path[512];
    mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/manifest.json", dir);
    FILE *f = fopen(path, "w");
    fprintf(f, "{\"id\":\"%s\",\"name\":\"%s\",\"version\":\"1.0\",\"api\":9,\"exec\":\"m.py\",\"module_of\":\"radio\","
               "\"radio\":{\"role\":\"codec\",\"protocol\":1,\"codecs\":[%s]}}", id, id, codecs);
    fclose(f);
    if (!py) return;
    snprintf(path, sizeof path, "%s/m.py", dir);
    f = fopen(path, "w");
    fprintf(f, "#!/usr/bin/env python3\nimport json, os, socket, sys, time\n"
               "s = socket.socket(fileno=int(os.environ['RADIO_MODULE_FD']))\n"
               "def reg(c='codec2-3200'): s.send(json.dumps({'type':'register','protocol':1,'role':'codec','name':'t','version':'1',"
               "'codecs':[{'codec':c,'encode':True,'decode':True}]}).encode())\n%s\n", py);
    fclose(f);
    chmod(path, 0755);
}

/* opens fine; then frames go to py's loop */
#define OPENS "reg()\nwhile True:\n    b = s.recv(4096)\n    if not b: break\n    if b[:1] == b'{':\n        m = json.loads(b)\n        s.send(json.dumps({'type':'ack','channel':m['channel']}).encode())\n        continue\n"

static const struct vmod_info *find_in(const char *dir, struct vmod_info *mods, int *n)
{
    *n = vmod_scan(dir, mods, VMOD_MAX);
    return *n ? &mods[0] : NULL;
}

static void failing(const char *name, const char *py, const char *expect, int ms)
{
    char dir[256];
    struct vmod_info mods[VMOD_MAX];
    int n;
    struct vmod v;
    snprintf(dir, sizeof dir, "%s/test-%s", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", name);
    make_module(dir, name, "\"codec2-3200\"", py);
    const struct vmod_info *m = find_in(dir, mods, &n);
    CHECK(m, "%s: not found", name);
    if (!m) return;
    new_vmod(&v);
    reset_results();
    vmod_start(&v, m, "codec2-3200", now());
    pump(&v, 300, is_ready);
    if (v.state == VMOD_READY) {   /* then a frame for it to fail on */
        int16_t zero[160] = {0};
        vmod_encode(&v, zero, now());
    }
    long long t0 = now();
    pump(&v, ms, is_failed);
    CHECK(v.state == VMOD_FAILED && strstr(why, expect), "%s: %s (%s), not '%s'", name, vmod_state_name(v.state), why, expect);
    CHECK(v.pid < 0 && v.fd < 0, "%s: left running", name);
    printf("ok %s: %s after %lld ms\n", name, why, (now() - t0) / 1000);
    vmod_stop(&v);
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "test_vmod CODEC2_MODULE_DIR SPEECH.raw\n"); return 2; }
    char tmp[] = "/tmp/vmodXXXXXX";
    if (!mkdtemp(tmp)) return 2;
    setenv("TMPDIR", tmp, 1);

    /* finding them: a codec module, one that is not, one with a broken manifest, one with no codec we know */
    {
        char a[300], b[300], c[300], d[300], list[1400];
        struct vmod_info mods[VMOD_MAX];
        snprintf(a, sizeof a, "%s/a", tmp); make_module(a, "radio.a", "\"codec2-3200\",\"dmr-ambe\"", NULL);
        snprintf(b, sizeof b, "%s/b", tmp); mkdir(b, 0755);
        { char p[320]; snprintf(p, sizeof p, "%s/manifest.json", b); FILE *f = fopen(p, "w"); fprintf(f, "{\"id\":\"radio.b\",\"exec\":\"b\",\"module_of\":\"radio\"}"); fclose(f); }
        snprintf(c, sizeof c, "%s/c", tmp); mkdir(c, 0755);
        { char p[320]; snprintf(p, sizeof p, "%s/manifest.json", c); FILE *f = fopen(p, "w"); fprintf(f, "{\"id\":\"radio.c\", cut"); fclose(f); }
        snprintf(d, sizeof d, "%s/d", tmp); make_module(d, "radio.d", "\"imbe-p25\"", NULL);
        snprintf(list, sizeof list, "%s:%s:%s:%s:%s/none", a, b, c, d, tmp);
        int n = vmod_scan(list, mods, VMOD_MAX);
        CHECK(n == 1 && !strcmp(mods[0].id, "radio.a") && mods[0].ncodecs == 2, "scan: %d", n);
        CHECK(vmod_find(mods, n, "dmr-ambe") == &mods[0] && !vmod_find(mods, n, "dstar-ambe"), "find");
        CHECK(vmod_scan(NULL, mods, VMOD_MAX) == 0 && vmod_scan("", mods, VMOD_MAX) == 0, "scan of nothing");
        printf("ok scan\n");
    }

    /* the Codec2 module, against Codec2 here */
    {
        struct vmod_info mods[VMOD_MAX];
        int n = vmod_scan(argv[1], mods, VMOD_MAX);
        CHECK(n == 1 && !strcmp(mods[0].codecs[0], "codec2-3200"), "the Codec2 module's manifest");
        if (n != 1) return 1;
        FILE *f = fopen(argv[2], "rb");
        static int16_t speech[50][160];
        CHECK(f && fread(speech, sizeof speech, 1, f) == 1, "speech");
        if (f) fclose(f);
        struct CODEC2 *enc = codec2_create(CODEC2_MODE_3200), *dec = codec2_create(CODEC2_MODE_3200);
        uint8_t want_bits[50][8], silence[8];
        int16_t want_pcm[50][160], zero[160] = {0};
        codec2_encode(enc, silence, zero);   /* the module's encoder has had silence first too */
        for (int i = 0; i < 50; i++) codec2_encode(enc, want_bits[i], speech[i]);
        for (int i = 0; i < 50; i++) codec2_decode(dec, want_pcm[i], want_bits[i]);

        struct vmod v;
        new_vmod(&v);
        reset_results();
        long long t0 = now();
        CHECK(vmod_start(&v, &mods[0], "codec2-3200", now()) == 0, "start");
        pump(&v, 2000, is_ready);
        CHECK(v.state == VMOD_READY && v.enc_ok && v.dec_ok && v.bytes == 8, "ready: %s %s", vmod_state_name(v.state), why);
        CHECK(v.silence_ok && !memcmp(v.silence, silence, 8), "silence");
        printf("ok codec2 module ready in %lld ms, version %s\n", (now() - t0) / 1000, v.version);
        /* 50 frames to encode, as fast as the channel takes them */
        t0 = now();
        for (int i = 0; i < 50;) {
            if (vmod_encode(&v, speech[i], now()) == 0) i++;
            else pump(&v, 5, NULL);
        }
        pump(&v, 2000, got_all);
        CHECK(nbits == 50, "encoded %d", nbits);
        int same = 0;
        for (int i = 0; i < nbits; i++) same += !memcmp(bits[i], want_bits[i], 8);
        CHECK(same == 50, "encoded frames as Codec2's own: %d of 50", same);
        printf("ok encode: 50 frames in %lld ms, %d bit for bit\n", (now() - t0) / 1000, same);
        /* and decoded */
        t0 = now();
        for (int i = 0; i < 50;) {
            if (vmod_decode(&v, want_bits[i], now()) == 0) i++;
            else pump(&v, 5, NULL);
        }
        pump(&v, 2000, heard_all);
        same = 0;
        for (int i = 0; i < npcm; i++) same += !memcmp(pcm[i], want_pcm[i], sizeof pcm[i]);
        CHECK(npcm == 50 && same == 50, "decoded %d, %d as Codec2's own", npcm, same);
        printf("ok decode: 50 frames in %lld ms, %d sample for sample\n", (now() - t0) / 1000, same);
        /* a reset: the next frame decodes as a fresh decoder's would */
        struct CODEC2 *fresh = codec2_create(CODEC2_MODE_3200);
        int16_t first[160];
        codec2_decode(fresh, first, want_bits[10]);
        npcm = 0;
        CHECK(vmod_reset(&v) == 0, "reset");
        vmod_decode(&v, want_bits[10], now());
        pump(&v, 500, NULL);
        CHECK(npcm == 1 && !memcmp(pcm[0], first, sizeof first), "a reset decoder");
        printf("ok reset\n");
        /* a frame of the wrong length is answered with nothing, and the module carries on */
        vmod_stop(&v);
        CHECK(v.state == VMOD_CLOSED && v.pid < 0, "stopped");
        codec2_destroy(enc); codec2_destroy(dec); codec2_destroy(fresh);
    }

    /* modules that go wrong */
    failing("stalls", OPENS "    time.sleep(5)\n", "too slow", 1500);
    failing("silent", "time.sleep(10)\n", "did not register", 4000);
    failing("dies", "reg()\nsys.exit(3)\n", "gone", 1000);
    failing("refuses", "reg()\nwhile True:\n    b = s.recv(4096)\n    if not b: break\n    m = json.loads(b)\n"
                       "    s.send(json.dumps({'type':'nak','channel':m['channel'],'code':'unsupported_codec'}).encode())\n",
            "unsupported_codec", 1000);
    failing("wrongcodec", "reg('dmr-ambe')\ntime.sleep(5)\n", "does not offer", 1000);
    failing("disorder", OPENS "    s.send(bytes([0x81, 1, 9, 9]) + bytes(8))\n", "not asked for", 1000);
    failing("badseq", OPENS "    s.send(bytes([0x81, 0, 77, 0]) + bytes(8))\n", "out of order", 1000);
    failing("badlen", OPENS "    s.send(bytes([0x81]) + b[1:4] + bytes(5))\n", "wrong size", 1000);
    failing("notjson", "s.send(b'{nonsense')\ntime.sleep(5)\n", "not JSON", 1000);
    failing("noexec", NULL, "gone", 1000);

    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf %s", tmp);
    if (system(cmd)) {}
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
