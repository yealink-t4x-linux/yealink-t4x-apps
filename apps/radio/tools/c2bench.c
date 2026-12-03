// SPDX-License-Identifier: AGPL-3.0-or-later
/* c2bench: how long Codec2 3200 takes on this processor, for M17. Run by hand
 * on the phone (the ARM build is in build/arm/tools after make tools), or on a
 * PC under qemu-arm for a rough count.
 *
 *   c2bench [-e] [FILE.raw]   8000 Hz 16-bit mono speech; without one, a
 *                             made-up vowel-like sound of four seconds.
 *                             -e: encode only (for counting instructions)
 *
 * It encodes every 20 ms frame, then decodes what it made, and says the
 * average and the slowest frame each way and how much of real time that is.
 * Codec2 is floating point and the phone's ARM1176 has no FPU, so the
 * question is whether it keeps up at all. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "codec2.h"

static long long now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int main(int argc, char **argv)
{
    int max = 8000 * 30;
    short *pcm = malloc(sizeof *pcm * (size_t)max);
    int n = 0, encode_only = argc > 1 && !strcmp(argv[1], "-e");
    if (encode_only) { argc--; argv++; }
    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb");
        if (!f) { perror(argv[1]); return 1; }
        n = (int)fread(pcm, sizeof *pcm, (size_t)max, f);
        fclose(f);
    } else {
        /* a voice-like buzz at 120 Hz with formants, and some noise */
        for (n = 0; n < 8000 * 4; n++) {
            double t = n / 8000.0, v = 0;
            for (int h = 1; h < 30; h++) {
                double f = 120.0 * h, a = exp(-pow((f - 700) / 300, 2)) + 0.5 * exp(-pow((f - 1200) / 400, 2)) + 0.05;
                v += a * sin(2 * M_PI * f * t);
            }
            pcm[n] = (short)(v * 3000 + (rand() % 200 - 100));
        }
    }
    struct CODEC2 *enc = codec2_create(CODEC2_MODE_3200), *dec = codec2_create(CODEC2_MODE_3200);
    int spf = codec2_samples_per_frame(enc), bpf = (codec2_bits_per_frame(enc) + 7) / 8;
    int frames = n / spf;
    if (frames < 1) { fprintf(stderr, "c2bench: not enough audio\n"); return 1; }
    unsigned char *bits = malloc((size_t)(bpf * frames));
    short out[320];
    long long et = 0, emax = 0, dt = 0, dmax = 0;
    for (int i = 0; i < frames; i++) {
        long long t0 = now_ns();
        codec2_encode(enc, bits + i * bpf, pcm + i * spf);
        long long d = now_ns() - t0;
        et += d;
        if (d > emax) emax = d;
    }
    for (int i = 0; i < frames && !encode_only; i++) {
        long long t0 = now_ns();
        codec2_decode(dec, out, bits + i * bpf);
        long long d = now_ns() - t0;
        dt += d;
        if (d > dmax) dmax = d;
    }
    double frame_ms = spf / 8.0;
    printf("c2bench: %d frames of %.0f ms (%d bytes each)\n", frames, frame_ms, bpf);
    printf("c2bench: encode %.2f ms a frame on average (%.1f%% of real time), slowest %.2f ms\n", et / 1e6 / frames,
           100.0 * et / 1e6 / frames / frame_ms, emax / 1e6);
    printf("c2bench: decode %.2f ms a frame on average (%.1f%% of real time), slowest %.2f ms\n", dt / 1e6 / frames,
           100.0 * dt / 1e6 / frames / frame_ms, dmax / 1e6);
    codec2_destroy(enc);
    codec2_destroy(dec);
    return 0;
}
