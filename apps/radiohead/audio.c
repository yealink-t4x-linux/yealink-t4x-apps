// SPDX-License-Identifier: AGPL-3.0-or-later
/* audio: resampling, playout and capture. See audio.h. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "audio.h"
#include "t48.h"

/* half-band low-pass, Blackman window: c[j] is the tap at +-(2j+1), Q15,
 * doubled for interpolation (the zeros between samples halve the power) */
static int32_t c_up[HB_TAPS], c_dn[HB_TAPS];

static void coeffs(void)
{
    static int done;
    if (done) return;
    done = 1;
    int len = 4 * HB_TAPS - 1;   /* taps from -(2T-1) to 2T-1 */
    for (int j = 0; j < HB_TAPS; j++) {
        double k = 2 * j + 1;
        double sinc = sin(M_PI * k / 2) / (M_PI * k);
        double n = k + (len - 1) / 2.0, w = 0.42 - 0.5 * cos(2 * M_PI * n / (len - 1)) + 0.08 * cos(4 * M_PI * n / (len - 1));
        c_dn[j] = (int32_t)lrint(sinc * w * 32768);
        c_up[j] = 2 * c_dn[j];
    }
}

static int16_t sat(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

void up2_init(struct up2 *u) { coeffs(); memset(u, 0, sizeof *u); }

void up2(struct up2 *u, const int16_t *in, int n, int16_t *out)
{
    /* h holds the last 2T inputs, oldest first; each new sample makes the
     * sample T back, and the point halfway between it and the next */
    for (int i = 0; i < n; i++) {
        memmove(u->h, u->h + 1, (2 * HB_TAPS - 1) * sizeof u->h[0]);
        u->h[2 * HB_TAPS - 1] = in[i];
        int m = HB_TAPS - 1;
        int32_t acc = 0;
        for (int j = 0; j < HB_TAPS; j++) acc += c_up[j] * (u->h[m - j] + u->h[m + 1 + j]);
        out[2 * i] = u->h[m];
        out[2 * i + 1] = sat((acc + 16384) >> 15);
    }
}

void down2_init(struct down2 *d) { coeffs(); memset(d, 0, sizeof *d); }

int down2(struct down2 *d, const int16_t *in, int n, int16_t *out)
{
    int k = 0, L = 4 * HB_TAPS, m = 2 * HB_TAPS - 1;
    for (int i = 0; i < n; i++) {
        memmove(d->h, d->h + 1, (size_t)(L - 1) * sizeof d->h[0]);
        d->h[L - 1] = in[i];
        if ((d->phase ^= 1) == 0) continue;
        int32_t acc = (int32_t)d->h[m] << 14;
        for (int j = 0; j < HB_TAPS; j++) acc += c_dn[j] * (d->h[m - 1 - 2 * j] + d->h[m + 1 + 2 * j]);
        out[k++] = sat((acc + 16384) >> 15);
    }
    return k;
}

/* ---------- playout ---------- */

#define FIFO 16000               /* one second at 16 kHz */
#define PRIME_MAX 7680           /* 480 ms at 16 kHz: the most held back */
#define PRIME_STEP 960           /* 60 ms more after each hole */

static int16_t fifo[FIFO];
static int fifo_n, playing, sound_ok = -1, gain = 512;
static int prime = 1920;          /* held back before playing: 120 ms, or what play_prime() says */
static unsigned holes;            /* ran out, then more came: counted for the receive stats */
static int dried;                /* ran out since the last push */
static long long hole_base, hole_at[4];   /* when the call began, and its first holes */
static int nhole_at;
static unsigned sound_dry0;      /* the phone's own count of its queue running dry, at the call's start */
/* the rate the phone plays at, measured: what it has taken from the queue since the call's sound started, over the
 * time, up to the first hole (while it plays silence it takes nothing) */
static long long rate_t0, rate_t1, rate_put, rate_taken1;
static int rate_done;

/* Drift: a sender's clock is never quite ours (FreeSTAR's parrot sent 1.1% slow), so a call's held-back sound would
 * run out, or grow, at a steady pace. After the 16 kHz upsampler, the sound is stretched or squeezed by up to
 * STRETCH_MAX, by linear interpolation (fine on speech that stops at 4 kHz), steered by how much is held back:
 * below the target, played slower; above it, faster. */
#define STRETCH_MAX 0.02
static double st_ratio = 1.0;     /* out samples per in: above 1, slower */
static double st_pos;             /* where the next out sample falls, from the sample before this push's first */
static int16_t st_prev;
static int st_have;
static long long st_in, st_out;   /* this call's, for the stats */

static void stretch_reset(void) { st_ratio = 1.0; st_pos = 0; st_have = 0; }

/* in: m samples at 16 kHz; out: what to play, at most m * (1 + STRETCH_MAX) + 2 */
static int stretch(const int16_t *in, int m, int16_t *out)
{
    if (m <= 0) return 0;
    double step = 1.0 / st_ratio;
    int n = 0;
    if (!st_have) { st_prev = in[0]; st_have = 1; }
    /* sample i of the stream here: i 0 is st_prev, i 1..m are in[0..m-1] */
    while (st_pos < m) {
        int i = (int)st_pos;
        double f = st_pos - i;
        int a = i ? in[i - 1] : st_prev, b = in[i];
        out[n++] = (int16_t)(a + (b - a) * f);
        st_pos += step;
    }
    st_pos -= m;
    st_prev = in[m - 1];
    st_in += m; st_out += n;
    return n;
}

/* the ratio, from what is held back (here and in the phone's queue) against what a call starts with */
static void stretch_steer(void)
{
    if (!playing || !sound_ok) return;
    double level = fifo_n + t48_sound_queued();
    double err = (prime - level) / (double)prime;          /* + short, - long */
    double want = 1.0 + 0.04 * err;
    if (want > 1.0 + STRETCH_MAX) want = 1.0 + STRETCH_MAX;
    if (want < 1.0 - STRETCH_MAX) want = 1.0 - STRETCH_MAX;
    st_ratio += (want - st_ratio) * 0.05;                  /* each push, 20 ms: about half a second to follow */
}
static struct up2 up;

/* above about -6 dBFS, squeeze rather than clip: past 16384 each step counts a quarter */
static int16_t soft(int32_t v)
{
    int32_t a = v < 0 ? -v : v;
    if (a > 16384) a = 16384 + (a - 16384) / 4;
    if (a > 32767) a = 32767;
    return (int16_t)(v < 0 ? -a : a);
}

void play_open(void)
{
    up2_init(&up);
    if (sound_ok < 0) {
        sound_ok = t48_sound_open() == 0;
        if (sound_ok) t48_sound_buffer(4096);
    }
}

void play_volume(int v)
{
    /* 256 is as decoded. App sound is quiet on the phone's loudspeaker even at
     * its top volume, so it is always lifted 4x (12 dB), and the level is the
     * phone's own (level 10): the shell plays it at v, 0 to 15, 2 dB a step on
     * the loudspeaker. An older shell keeps the owner's Apps volume, so the
     * level is applied here instead, in the same 2 dB steps. Main thread only. */
    static const int g[16] = {0, 41, 51, 64, 81, 102, 129, 162, 204, 257, 324, 408, 513, 646, 813, 1024};
    v = v < 0 ? 0 : v > 15 ? 15 : v;
    if (t48_volume_own()) {
        gain = 1024;
        t48_sound_volume(v);
    } else {
        gain = g[v];
    }
}

void play_push(const int16_t *pcm, int n)
{
    int16_t o[512], s[600];
    if (dried && n > 0) {   /* a hole: hold back more from now on, in this call */
        holes++; dried = 0;
        if (nhole_at < 4) hole_at[nhole_at++] = t48_now_us();
        if (prime + PRIME_STEP <= PRIME_MAX) prime += PRIME_STEP;
    }
    while (n > 0) {
        int k = n > 256 ? 256 : n;
        up2(&up, pcm, k, o);
        stretch_steer();
        int m = stretch(o, 2 * k, s);
        for (int i = 0; i < m; i++) s[i] = soft(((int32_t)s[i] * gain) >> 8);
        int room = FIFO - fifo_n, put = m > room ? room : m;
        memcpy(fifo + fifo_n, s, (size_t)put * sizeof s[0]);
        fifo_n += put;
        pcm += k; n -= k;
    }
}

void play_tick(void)
{
    if (!sound_ok) { fifo_n = 0; return; }
    if (!playing && fifo_n >= prime) playing = 1;
    if (playing && fifo_n > 0) {
        int k = t48_sound_put(fifo, fifo_n);
        if (k > 0 && !rate_t0) rate_t0 = t48_now_us();
        rate_put += k;
        memmove(fifo, fifo + k, (size_t)(fifo_n - k) * sizeof fifo[0]);
        fifo_n -= k;
    }
    if (playing && fifo_n == 0 && t48_sound_queued() == 0) {
        playing = 0; dried = 1;
        if (rate_t0 && !rate_done) { rate_done = 1; rate_t1 = t48_now_us(); rate_taken1 = rate_put; }
    }
}

unsigned play_holes(void) { return holes; }
void play_prime(int ms) { prime = ms * 16; if (prime > PRIME_MAX) prime = PRIME_MAX; }
void play_hole_reset(void)
{
    dried = 0;
    nhole_at = 0;
    hole_base = t48_now_us();
    sound_dry0 = sound_ok ? t48_sound_dry() : 0;
    rate_t0 = rate_t1 = rate_put = rate_taken1 = 0;
    rate_done = 0;
    st_in = st_out = 0;
}

/* how much this call's sound was stretched, in tenths of a percent: + slower, - faster */
int play_stretch(void) { return st_in ? (int)((st_out - st_in) * 1000 / st_in) : 0; }

/* samples a second the phone took, over the call so far (to its first hole): 0 if too short to say */
int play_rate(void)
{
    long long t1 = rate_done ? rate_t1 : t48_now_us();
    long long taken = rate_done ? rate_taken1 : rate_put - (sound_ok ? t48_sound_queued() : 0);
    if (!rate_t0 || t1 - rate_t0 < 3000000) return 0;
    return (int)(taken * 1000000 / (t1 - rate_t0));
}

/* where the holes since play_hole_reset() were, as text ("4.1 s, 9.0 s"), and how often the phone's own sound ran
 * dry meanwhile: its count, which a hole RadioHead made of its own would not add to */
void play_hole_report(char *out, int n, unsigned *sound_dry)
{
    int k = 0;
    out[0] = 0;
    for (int i = 0; i < nhole_at && k < n - 12; i++)
        k += snprintf(out + k, (size_t)(n - k), "%s%.1f s", i ? ", " : "", (hole_at[i] - hole_base) / 1e6);
    *sound_dry = sound_ok ? t48_sound_dry() - sound_dry0 : 0;
}

void play_flush(void) { fifo_n = 0; playing = 0; dried = 0; up2_init(&up); stretch_reset(); }
int play_active(void) { return fifo_n > 0 || (sound_ok && t48_sound_queued() > 0); }

/* ---------- capture ---------- */

#define CAP 4000                 /* half a second at 8 kHz */

static int16_t cap[CAP];
static int cap_n, cap_on, cap_tone, level, peak_raw;
static unsigned tone_phase;
static struct down2 dn;

void cap_start(int tone)
{
    down2_init(&dn);
    cap_n = 0;
    cap_on = 1;
    cap_tone = tone;
    tone_phase = 0;
    level = 0;
}

void cap_stop(void) { cap_on = 0; cap_n = 0; }

void cap_tick(void)
{
    int16_t in[640], o[320];
    if (!cap_on || cap_tone) return;
    for (;;) {
        int n = t48_mic_read(in, 640);
        if (n <= 0) break;
        int k = down2(&dn, in, n, o);
        if (cap_n + k > CAP) cap_n = 0;   /* far behind: start again from now */
        memcpy(cap + cap_n, o, (size_t)k * sizeof o[0]);
        cap_n += k;
    }
}

void cap_frame(int16_t out[160])
{
    int peak = 0;
    if (cap_tone) {
        /* 1 kHz with a slow warble, at a quarter of full scale */
        for (int i = 0; i < 160; i++, tone_phase++) {
            double f = 1000 + 200 * sin(2 * M_PI * tone_phase / 16000.0);
            static double ph;
            ph += 2 * M_PI * f / 8000;
            out[i] = (int16_t)(8000 * sin(ph));
        }
        peak = 8000;
    } else if (cap_n >= 160) {
        memcpy(out, cap, 160 * sizeof out[0]);
        memmove(cap, cap + 160, (size_t)(cap_n - 160) * sizeof cap[0]);
        cap_n -= 160;
        for (int i = 0; i < 160; i++) { int a = out[i] < 0 ? -out[i] : out[i]; if (a > peak) peak = a; }
    } else {
        memset(out, 0, 160 * sizeof out[0]);
    }
    level = peak * 100 / 32768;
    peak_raw = peak;
}

int cap_level(void) { return level; }
int cap_peak(void) { return peak_raw; }
