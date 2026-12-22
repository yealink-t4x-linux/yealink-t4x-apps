// SPDX-License-Identifier: AGPL-3.0-or-later
/* ambetest: check a DVSI AMBE chip on a serial port, outside the app.
 *
 *   ambetest PORT                 reset, identify, then encode one second of a
 *                                 1 kHz tone on channel 0 and decode it on the
 *                                 last channel; say how much of the tone came back
 *   ambetest PORT enc IN.raw OUT.ambe    8 kHz signed 16-bit host-order PCM to 9-byte frames
 *   ambetest PORT dec IN.ambe OUT.raw    and back
 *
 * Run as root on the phone while no app has the port. */
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../ambe.h"

static long long now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int16_t *pcm_out;
static int pcm_n, pcm_cap;
static uint8_t *bits_out;
static int bits_n, bits_cap;
static int answers;

static void on_pcm(void *ctx, int ch, const int16_t *pcm, int n)
{
    (void)ctx; (void)ch;
    if (pcm_n + n > pcm_cap) { pcm_cap = (pcm_n + n) * 2; pcm_out = realloc(pcm_out, (size_t)pcm_cap * 2); }
    memcpy(pcm_out + pcm_n, pcm, (size_t)n * 2);
    pcm_n += n;
    answers++;
}

static void on_bits(void *ctx, int ch, const uint8_t *b)
{
    (void)ctx; (void)ch;
    if (bits_n + AMBE_BYTES > bits_cap) { bits_cap = (bits_n + AMBE_BYTES) * 2; bits_out = realloc(bits_out, (size_t)bits_cap); }
    memcpy(bits_out + bits_n, b, AMBE_BYTES);
    bits_n += AMBE_BYTES;
    answers++;
}

static void on_state(void *ctx, enum ambe_state st, const char *why)
{
    (void)ctx;
    fprintf(stderr, "ambetest: %s (%s)\n", ambe_state_name(st), why);
}

static void pump(struct ambe *a, int ms)
{
    long long until = now_us() + ms * 1000LL;
    while (now_us() < until) {
        struct pollfd p = {a->fd, POLLIN, 0};
        poll(&p, 1, 10);
        if (p.revents & POLLIN) ambe_read(a, now_us());
        ambe_tick(a, now_us());
    }
}

/* wait for all answers, at most ms */
static int settle(struct ambe *a, int want, int ms)
{
    long long until = now_us() + ms * 1000LL;
    while (answers < want && now_us() < until && a->state == AMBE_READY) {
        struct pollfd p = {a->fd, POLLIN, 0};
        poll(&p, 1, 10);
        if (p.revents & POLLIN) ambe_read(a, now_us());
        ambe_tick(a, now_us());
    }
    return answers >= want;
}

static double goertzel(const int16_t *x, int n, double f, double rate)
{
    double w = 2 * M_PI * f / rate, c = 2 * cos(w), s1 = 0, s2 = 0;
    for (int i = 0; i < n; i++) { double s = x[i] + c * s1 - s2; s2 = s1; s1 = s; }
    return (s1 * s1 + s2 * s2 - c * s1 * s2) / ((double)n * n / 4);
}

static void *slurp(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); *len = ftell(f); fseek(f, 0, SEEK_SET);
    void *b = malloc((size_t)*len + 1);
    if (fread(b, 1, (size_t)*len, f) != (size_t)*len) { perror(path); exit(1); }
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    struct ambe a;
    memset(&a, 0, sizeof a);
    if (argc < 2) { fprintf(stderr, "usage: ambetest PORT [enc|dec IN OUT]\n"); return 2; }
    int fd = open(argv[1], O_RDWR | O_NOCTTY);
    if (fd < 0) { perror(argv[1]); return 1; }
    a.on_pcm = on_pcm; a.on_bits = on_bits; a.on_state = on_state;
    long long t0 = now_us();
    ambe_start(&a, fd);
    while (a.state != AMBE_READY && a.state != AMBE_FAILED && now_us() - t0 < 6000000) pump(&a, 50);
    if (a.state != AMBE_READY) { fprintf(stderr, "ambetest: not ready\n"); return 1; }
    printf("product %s, version %s, %d channel(s), ready in %lld ms\n", a.product, a.version, a.channels,
           (now_us() - t0) / 1000);
    int last = a.channels - 1;

    if (argc == 5 && !strcmp(argv[2], "enc")) {
        long len; int16_t *in = slurp(argv[3], &len);
        int frames = (int)(len / 2 / AMBE_SAMPLES);
        for (int i = 0; i < frames; i++) { ambe_encode(&a, 0, in + i * AMBE_SAMPLES); settle(&a, i + 1, 1000); }
        FILE *o = fopen(argv[4], "wb"); fwrite(bits_out, 1, (size_t)bits_n, o); fclose(o);
        printf("%d frames encoded\n", bits_n / AMBE_BYTES);
        return 0;
    }
    if (argc == 5 && !strcmp(argv[2], "dec")) {
        long len; uint8_t *in = slurp(argv[3], &len);
        int frames = (int)(len / AMBE_BYTES);
        for (int i = 0; i < frames; i++) { ambe_decode(&a, last, in + i * AMBE_BYTES); settle(&a, i + 1, 1000); }
        FILE *o = fopen(argv[4], "wb"); fwrite(pcm_out, 2, (size_t)pcm_n, o); fclose(o);
        printf("%d frames decoded\n", pcm_n / AMBE_SAMPLES);
        return 0;
    }

    /* the tone, encoded a frame at a time, as the app will */
    enum { FRAMES = 50 };
    int16_t tone[AMBE_SAMPLES * FRAMES];
    for (int i = 0; i < AMBE_SAMPLES * FRAMES; i++) tone[i] = (int16_t)(8000 * sin(2 * M_PI * 1000 * i / 8000.0));
    long long t = now_us();
    for (int i = 0; i < FRAMES; i++) {
        if (ambe_encode(&a, 0, tone + i * AMBE_SAMPLES) < 0) { fprintf(stderr, "encode refused\n"); return 1; }
        if (!settle(&a, i + 1, 1000)) { fprintf(stderr, "no answer to encode %d\n", i); return 1; }
    }
    long long enc_us = now_us() - t;
    printf("encoded %d frames, %lld us each; first: ", bits_n / AMBE_BYTES, enc_us / FRAMES);
    for (int i = 0; i < AMBE_BYTES; i++) printf("%02x", bits_out[AMBE_BYTES * 10 + i]);
    printf("\n");

    answers = 0;
    t = now_us();
    for (int i = 0; i < FRAMES; i++) {
        if (ambe_decode(&a, last, bits_out + i * AMBE_BYTES) < 0) { fprintf(stderr, "decode refused\n"); return 1; }
        if (!settle(&a, i + 1, 1000)) { fprintf(stderr, "no answer to decode %d\n", i); return 1; }
    }
    long long dec_us = now_us() - t;
    /* skip the first 200 ms: the vocoder's delay and start */
    int from = AMBE_SAMPLES * 10, n = pcm_n - from;
    double total = 0;
    for (int i = from; i < pcm_n; i++) total += (double)pcm_out[i] * pcm_out[i];
    total /= n;
    double at1k = goertzel(pcm_out + from, n, 1000, 8000) / 2;
    printf("decoded %d samples, %lld us a frame; rms %.0f, %.0f%% of the power at 1 kHz\n", pcm_n, dec_us / FRAMES,
           sqrt(total), total > 0 ? 100 * at1k / total : 0);

    /* pipelined: all at once, as a burst of three would be */
    answers = 0; bits_n = 0;
    t = now_us();
    for (int i = 0; i < 3; i++) ambe_encode(&a, i % a.channels, tone + i * AMBE_SAMPLES);
    settle(&a, 3, 1000);
    printf("three encodes at once: %lld us\n", (now_us() - t));
    printf("errors %lu\n", a.errors);
    return total > 0 && at1k / total > 0.5 ? 0 : 1;
}
