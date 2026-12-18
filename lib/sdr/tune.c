/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * tune: the modes, filters, steps and bands, and how a tune, a band, a
 * zoom or a pan moves the frequency and the view together. Moved here from
 * the UberSDR app's ui.c and bands.c, unchanged, so every app tunes alike.
 * Each change returns what the receiver needs sent (SDR_SEND_*): sdr_send()
 * sends it.
 */
#include <stdio.h>
#include <string.h>
#include "sdr.h"

#define CW_PITCH 700

const sdr_mode sdr_modes[] = {
    {"usb", "USB", 4, {1800, 2400, 2700, 3000}, 2},
    {"lsb", "LSB", 4, {1800, 2400, 2700, 3000}, 2},
    {"cwu", "CW-U", 2, {250, 500}, 1},
    {"cwl", "CW-L", 2, {250, 500}, 1},
    {"am", "AM", 3, {6000, 9000, 12000}, 1},
};
const int sdr_mode_count = (int)(sizeof sdr_modes / sizeof *sdr_modes);

const int sdr_steps[] = {100, 1000, 3000, 5000, 9000, 10000, 100000, 1000000};
const char *const sdr_step_labels[] = {"0.1k", "1k", "3k", "5k", "9k", "10k", "100k", "1M"};
const int sdr_step_count = (int)(sizeof sdr_steps / sizeof *sdr_steps);

/* The usual Region 1 centres; a band is a view and a tuning point, not a
 * limit, and free tuning goes anywhere in 0-30 MHz. */
const sdr_band sdr_bands[] = {
    /* name    low         high        tune        mode    low Hz  high Hz  span */
    {"160m", 1800000, 2000000, 1840000, "lsb", -2750, -50, 200000},
    {"80m", 3500000, 3800000, 3650000, "lsb", -2750, -50, 300000},
    {"60m", 5351500, 5366500, 5355000, "usb", 50, 2750, 15000},
    {"40m", 7000000, 7200000, 7074000, "lsb", -2750, -50, 200000},
    {"30m", 10100000, 10150000, 10136000, "cwu", 450, 950, 50000},
    {"20m", 14000000, 14350000, 14074000, "usb", 50, 2750, 350000},
    {"17m", 18068000, 18168000, 18100000, "usb", 50, 2750, 100000},
    {"15m", 21000000, 21450000, 21074000, "usb", 50, 2750, 450000},
    {"12m", 24890000, 24990000, 24915000, "usb", 50, 2750, 100000},
    {"10m", 28000000, 29700000, 28074000, "usb", 50, 2750, 1700000},
    {"MW", 531000, 1602000, 1000000, "am", -4500, 4500, 1071000},
    {"SW", 5900000, 26100000, 6000000, "am", -4500, 4500, 2000000},
};
const int sdr_band_count = (int)(sizeof sdr_bands / sizeof *sdr_bands);

int sdr_mode_index(const char *key)
{
    for (int i = 0; i < sdr_mode_count; i++)
        if (!strcmp(sdr_modes[i].key, key)) return i;
    return 0;
}

void sdr_mode_edges(int mi, int filter, int *low, int *high)
{
    int w = sdr_modes[mi].width[filter < 0 || filter >= sdr_modes[mi].n ? sdr_modes[mi].def : filter];
    switch (mi) {
    case 0: *low = 50; *high = 50 + w; break;
    case 1: *high = -50; *low = -50 - w; break;
    case 2: *low = CW_PITCH - w / 2; *high = CW_PITCH + w / 2; break;
    case 3: *low = -CW_PITCH - w / 2; *high = -CW_PITCH + w / 2; break;
    default: *low = -w / 2; *high = w / 2; break;
    }
}

int sdr_filter_for_width(int mi, int width)
{
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < sdr_modes[mi].n; i++) {
        int d = sdr_modes[mi].width[i] - width;
        if (d < 0) d = -d;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

void sdr_fmt_width(char *out, size_t n, int width)
{
    if (width >= 1000 && width % 1000 == 0) snprintf(out, n, "%dk", width / 1000);
    else if (width >= 1000) snprintf(out, n, "%.1fk", width / 1000.0);
    else snprintf(out, n, "%d", width);
}

void sdr_fmt_freq(char *out, size_t n, long long hz)
{
    if (hz < 0) hz = 0;
    if (hz > SDR_TOP_HZ) hz = SDR_TOP_HZ;
    snprintf(out, n, "%lld.%03lld.%03lld", hz / 1000000, (hz / 1000) % 1000, hz % 1000);
}

void sdr_fmt_mhz(char *out, size_t n, long long hz)
{
    snprintf(out, n, "%.3f", hz / 1000000.0);
}

long long sdr_clamp_hz(long long hz)
{
    if (hz < 0) return 0;
    if (hz > SDR_TOP_HZ) return SDR_TOP_HZ;
    return hz;
}

/* Two and a half times the view survives the receiver rounding its bin
 * width down; the receiver caps at 30 MHz. */
long long sdr_source_span(long long view)
{
    long long s;
    if (view <= 0) return SDR_TOP_HZ;
    s = view * 5 / 2;
    if (s > SDR_TOP_HZ || s < view) s = SDR_TOP_HZ;
    return s;
}

/* one label about every 100 pixels, rounded to 1, 2 or 5 times a power */
long long sdr_nice_step(long long span, int width)
{
    long long want = span / (width / 100 < 1 ? 1 : width / 100);
    long long p = 1;
    while (p * 10 <= want) p *= 10;
    if (want <= p) return p;
    if (want <= p * 2) return p * 2;
    if (want <= p * 5) return p * 5;
    return p * 10;
}

/* ---------- the tuner ---------- */

void sdr_tuner_init(sdr_tuner *t)
{
    memset(t, 0, sizeof *t);
    t->freq = 7074000;
    snprintf(t->mode, sizeof t->mode, "usb");
    t->filter = sdr_modes[0].def;
    sdr_mode_edges(0, t->filter, &t->bwlow, &t->bwhigh);
    t->step = SDR_STEP_DEFAULT;
    t->band = -1;
    t->center = t->freq;
    t->span = 200000;
    t->bin_hz = (double)sdr_source_span(t->span) / 1024.0;
}

int sdr_tune_to(sdr_tuner *t, long long f)
{
    int what = SDR_SEND_TUNE;
    f = sdr_clamp_hz(f);
    t->freq = f;
    t->band = -1;
    if (t->span <= 0) t->span = 200000;
    if (f < t->center - t->span / 2 || f > t->center + t->span / 2) {
        t->center = f;
        t->bin_hz = (double)sdr_source_span(t->span) / 1024.0;
        what |= SDR_SEND_ZOOM;
    }
    return what;
}

int sdr_tune_by(sdr_tuner *t, long long d) { return sdr_tune_to(t, t->freq + d); }

int sdr_set_mode(sdr_tuner *t, int mi)
{
    if (mi < 0 || mi >= sdr_mode_count) return 0;
    snprintf(t->mode, sizeof t->mode, "%s", sdr_modes[mi].key);
    t->filter = sdr_modes[mi].def;
    sdr_mode_edges(mi, t->filter, &t->bwlow, &t->bwhigh);
    return SDR_SEND_TUNE;
}

int sdr_cycle_mode(sdr_tuner *t) { return sdr_set_mode(t, (sdr_mode_index(t->mode) + 1) % sdr_mode_count); }

int sdr_set_filter(sdr_tuner *t, int filter)
{
    int mi = sdr_mode_index(t->mode);
    if (filter < 0 || filter >= sdr_modes[mi].n) return 0;
    t->filter = filter;
    sdr_mode_edges(mi, t->filter, &t->bwlow, &t->bwhigh);
    return SDR_SEND_TUNE;
}

int sdr_cycle_filter(sdr_tuner *t)
{
    int mi = sdr_mode_index(t->mode);
    return sdr_set_filter(t, (t->filter + 1) % sdr_modes[mi].n);
}

int sdr_set_band(sdr_tuner *t, int i)
{
    const sdr_band *b;
    int mi;
    if (i < 0 || i >= sdr_band_count) return 0;
    b = &sdr_bands[i];
    mi = sdr_mode_index(b->mode);
    snprintf(t->mode, sizeof t->mode, "%s", b->mode);
    t->bwlow = b->bw_low;
    t->bwhigh = b->bw_high;
    t->filter = sdr_filter_for_width(mi, b->bw_high - b->bw_low);
    t->freq = b->frequency;
    t->center = (b->low + b->high) / 2;
    t->span = b->span;
    t->bin_hz = (double)sdr_source_span(b->span) / 1024.0;
    t->band = i;
    /* broadcast channels are spaced 9 kHz in MW and 5 kHz in SW */
    if (!strcmp(b->name, "MW")) t->step = SDR_STEP_MW;
    else if (!strcmp(b->name, "SW")) t->step = SDR_STEP_SW;
    else t->step = SDR_STEP_DEFAULT;
    return SDR_SEND_TUNE | SDR_SEND_ZOOM;
}

int sdr_cycle_band(sdr_tuner *t) { return sdr_set_band(t, t->band < 0 ? 0 : (t->band + 1) % sdr_band_count); }

int sdr_zoom_set(sdr_tuner *t, long long span)
{
    if (span < 5000) span = 5000;
    if (span > SDR_TOP_HZ) span = SDR_TOP_HZ;
    t->center = t->freq;
    t->span = span;
    t->bin_hz = (double)sdr_source_span(span) / 1024.0;
    return SDR_SEND_ZOOM;
}

int sdr_zoom_by(sdr_tuner *t, double factor)
{
    long long span = t->span;
    if (span <= 0) span = 200000;
    return sdr_zoom_set(t, (long long)(span * factor));
}

int sdr_zoom_cycle(sdr_tuner *t)
{
    long long span = t->span;
    if (span <= 0) span = 200000;
    return sdr_zoom_set(t, span <= 5000 ? SDR_TOP_HZ : span / 2);
}

int sdr_pan_px(sdr_tuner *t, int dx, int width, long long start_center)
{
    long long span = t->span, newc;
    if (span <= 0 || width <= 0) return 0;
    newc = start_center - (long long)dx * span / width;
    if (newc < span / 2) newc = span / 2;
    if (newc > SDR_TOP_HZ - span / 2) newc = SDR_TOP_HZ - span / 2;
    if (newc < 0) newc = 0;
    t->center = newc;
    return SDR_SEND_PAN;
}

int sdr_go_to(sdr_tuner *t, long long f)
{
    int what = sdr_tune_to(t, f);
    return what | sdr_zoom_set(t, t->span > 1000000 || t->span <= 0 ? 200000 : t->span);
}
