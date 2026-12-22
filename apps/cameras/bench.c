// SPDX-License-Identifier: AGPL-3.0-or-later
/* bench: how fast one camera can be on this phone, run by hand over SSH
 * (make bench, then copy build/arm/cameras-bench to the phone):
 *     cameras-bench URL [COUNT] [WIDTH HEIGHT] [nodeblock]
 * fetches the picture COUNT times (default 20) the way the app does and
 * decodes each into a WIDTH x HEIGHT box (default 800 x 480, the whole
 * screen), printing how long each part took. With an rtsp:// address it
 * takes COUNT pictures of the stream instead, and nodeblock turns off the
 * stream's deblocking filter. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "fetch.h"
#include "picture.h"
#include "rtsp.h"
#include "vdec.h"

static double ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s URL [COUNT] [WIDTH HEIGHT]\n", argv[0]);
        return 2;
    }
    int n = argc > 2 ? atoi(argv[2]) : 20, bw = argc > 4 ? atoi(argv[3]) : 800, bh = argc > 4 ? atoi(argv[4]) : 480;
    if (!strncmp(argv[1], "rtsp://", 7)) {
        int deblock = !(argc > 5 && !strcmp(argv[5], "nodeblock"));
        rtsp *r = rtsp_new(argv[1]);
        vdec *v = vdec_new(deblock);
        uint32_t *out = malloc((size_t)bw * bh * 4);
        char err[64];
        if (!r || !v || !out) return 1;
        double t0 = ms();
        if (rtsp_start(r, err, sizeof err) < 0) { printf("start failed: %s\n", err); return 1; }
        size_t pl;
        const uint8_t *params = rtsp_params(r, &pl);
        printf("started in %.0f ms (%s), SDP gave %zu bytes of SPS and PPS\n", ms() - t0, rtsp_where(r), pl);
        int w = 0, h = 0, pics = 0, seen_key = 0;
        double tdec = 0, first = 0, start = ms();
        if (pl) {
            static uint8_t pb[600];
            memcpy(pb, params, pl);
            vdec_picture(v, pb, pl, out, bw, bh, 0, &w, &h, err, sizeof err);
        }
        while (pics < n) {
            const uint8_t *au;
            size_t len;
            if (rtsp_next(r, &au, &len, err, sizeof err) < 0) { printf("stream failed: %s\n", err); break; }
            int key = 0;
            for (size_t i = 0; i + 4 < len; i++)
                if (!au[i] && !au[i + 1] && au[i + 2] == 1 && (au[i + 3] & 0x1F) == 5) { key = 1; break; }
            if (!seen_key && !key) continue;
            if (!seen_key) { seen_key = 1; first = ms(); printf("first key picture after %.0f ms\n", first - t0); }
            double a = ms();
            int got = vdec_picture(v, au, len, out, bw, bh, 0, &w, &h, err, sizeof err);
            double b = ms();
            if (got < 0) { printf("decode failed: %s\n", err); break; }
            if (got) { pics++; tdec += b - a; }
            if (got && (pics <= 3 || key)) printf("%3d: %zu bytes%s, %d x %d, decode and fit %.0f ms\n", pics, len, key ? " (key)" : "", w, h, b - a);
        }
        double all = ms() - first;
        if (pics > 1)
            printf("%d pictures in %.1f s: %.2f a second; decode and fit %.1f ms each, so %.0f%% of the processor\n", pics, all / 1000,
                   (pics - 1) * 1000.0 / all, tdec / pics, tdec / all * 100);
        rtsp_stop(r);
        (void)start;
        return pics ? 0 : 1;
    }
    fetcher *f = fetch_new(argv[1]);
    picture *p = picture_new();
    uint32_t *box = malloc((size_t)bw * bh * 4);
    if (!f || !p || !box) return 1;
    double tf = 0, td = 0, start = ms();
    int good = 0;
    for (int i = 0; i < n; i++) {
        char err[64];
        unsigned char *jpg;
        size_t len;
        int w, h, sc;
        double t0 = ms();
        if (fetch_get(f, &jpg, &len, err, sizeof err) < 0) {
            printf("%2d: fetch failed: %s\n", i + 1, err);
            continue;
        }
        double t1 = ms();
        if (picture_make(p, jpg, len, box, bw, bh, 0, &w, &h, &sc, err, sizeof err) < 0) {
            printf("%2d: decode failed: %s\n", i + 1, err);
            continue;
        }
        double t2 = ms();
        printf("%2d: %zu bytes, %d x %d read at 1/%d: fetch %.0f ms, decode %.0f ms\n", i + 1, len, w, h, 1 << sc, t1 - t0, t2 - t1);
        tf += t1 - t0;
        td += t2 - t1;
        good++;
    }
    if (good)
        printf("%d of %d: fetch %.0f ms, decode %.0f ms on average; %.1f pictures a second one after another\n",
               good, n, tf / good, td / good, good * 1000.0 / (ms() - start));
    return good ? 0 : 1;
}
