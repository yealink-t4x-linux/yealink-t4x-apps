/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * waterfall: draws a spectrum store (sdr.h) for a view. Moved here from the
 * UberSDR app's ui.c, unchanged in what it draws, so any app shows the same
 * waterfall:
 *
 *   - colours from a 256-step palette, each row's levels taken over its own
 *     noise floor (the row's 5th percentile), 0 to 60 dB;
 *   - rows kept rendered, so a new row costs one row and a copy;
 *   - the receiver is asked for more than the view (sdr_source_span), and a
 *     row from another view (before a zoom or a pan) is rescaled into this
 *     one, so the history stays on screen until fresh rows arrive;
 *   - the passband a little opaque, the tuning marker over it, and a scale.
 */
#include <math.h>
#include <string.h>
#include "sdr.h"

#define TH t48_theme_now()

static void make_lut(sdr_waterfall *wf)
{
    for (int i = 0; i < 256; i++) {
        double x = i / 255.0;
        int r = (int)(255.0 * (1.5 - fabs(4.0 * x - 3.0)));
        int g = (int)(255.0 * (1.5 - fabs(4.0 * x - 2.0)));
        int b = (int)(255.0 * (1.5 - fabs(4.0 * x - 1.0)));
        if (r < 0) r = 0;
        if (r > 255) r = 255;
        if (g < 0) g = 0;
        if (g > 255) g = 255;
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        if (i == 0) { r = g = b = 0; }
        wf->lut[i] = T48_RGB(r, g, b);
    }
    for (int i = 0; i <= 60; i++) wf->db_pal[i] = wf->lut[i * 255 / 60];
}

void sdr_waterfall_init(sdr_waterfall *wf)
{
    wf->serial = -1;
    wf->w = 0;
    wf->bins = 0;
    wf->center = wf->span = 0;
    wf->bm_bins = wf->bm_w = 0;
    wf->bm_vc = wf->bm_vs = wf->bm_sc = wf->bm_ss = 0;
    make_lut(wf);
}

/* The noise floor of one row: its 5th percentile, from a 256-bin histogram. */
static int row_base(const uint8_t *rp, int bins)
{
    int hist[256] = {0};
    int want, cum = 0;

    if (bins <= 0) return 0;
    for (int i = 0; i < bins; i++) hist[rp[i]]++;
    want = bins / 20;
    if (want < 1) want = 1;
    for (int v = 0; v < 256; v++) {
        cum += hist[v];
        if (cum >= want) return v;
    }
    return 0;
}

static void wf_row(sdr_waterfall *wf, int row, const uint8_t *rp, int bins, int w)
{
    uint32_t *dst = wf->px[row];
    int base = row_base(rp, bins);

    for (int xx = 0; xx < w; xx++) {
        int b = wf->bin_map[xx], d;
        if (b < 0 || b >= bins) { dst[xx] = 0; continue; }
        d = rp[b] - base;
        if (d < 0) d = 0;
        else if (d > 60) d = 60;
        dst[xx] = wf->db_pal[d];
    }
}

/* A row from an older view, rescaled into the current one. The old rows keep
 * their own centre and span, so a zoom can show the history at the new scale
 * until fresh rows arrive. */
static void wf_row_map(sdr_waterfall *wf, int row, const uint8_t *rp,
                       int rb, long long rc, long long rs,
                       long long sc, long long ss,
                       long long vc, long long vs, int bins, int w)
{
    uint32_t *dst = wf->px[row];
    int base;

    if (rb == bins && rc == sc && rs == ss) {
        wf_row(wf, row, rp, bins, w);
        return;
    }
    if (rb <= 0 || rs <= 0) {
        for (int xx = 0; xx < w; xx++) dst[xx] = 0;
        return;
    }
    base = row_base(rp, rb);
    {
        double old_low = (double)rc - (double)rs / 2.0;
        double new_low = (double)vc - (double)vs / 2.0;
        double step = (double)rb * (double)vs / ((double)rs * w);
        double off = (new_low - old_low) * (double)rb / (double)rs;
        for (int xx = 0; xx < w; xx++) {
            int b = (int)(off + xx * step);
            if (b < 0 || b >= rb) {
                dst[xx] = 0;
            } else {
                int d = rp[b] - base;
                if (d < 0) d = 0;
                else if (d > 60) d = 60;
                dst[xx] = wf->db_pal[d];
            }
        }
    }
}

void sdr_waterfall_passband(t48_surface *s, int x0, int y0, int w, int h, long long center, long long span,
                            long long freq, int bwlow, int bwhigh)
{
    long long low = center - span / 2, high = center + span / 2;

    {
        long long p1 = freq + bwlow, p2 = freq + bwhigh;
        if (p1 > p2) { long long t = p1; p1 = p2; p2 = t; }
        if (p1 < low) p1 = low;
        if (p2 > high) p2 = high;
        if (p2 > p1) {
            int x1 = x0 + (int)((double)(p1 - low) * w / (double)span);
            int x2 = x0 + (int)((double)(p2 - low) * w / (double)span);
            if (x1 < x0) x1 = x0;
            if (x2 > x0 + w) x2 = x0 + w;
            if (x2 <= x1) x2 = x1 + 1;
            t48_fill_alpha(s, x1, y0, x2 - x1, h, T48_RGB(255, 210, 120), 64);
            t48_fill_alpha(s, x1, y0, 1, h, T48_RGB(255, 210, 120), 110);
            if (x2 - 1 > x1)
                t48_fill_alpha(s, x2 - 1, y0, 1, h, T48_RGB(255, 210, 120), 110);
        }
    }
    if (freq >= low && freq <= high) {
        int mx = x0 + (int)((double)(freq - low) * w / (double)span);
        for (int yy = 0; yy < h; yy++)
            s->px[(size_t)(y0 + yy) * s->stride + mx] = T48_RGB(255, 80, 50);
        t48_fill(s, mx - 3, y0, 7, 4, T48_RGB(255, 80, 50));
    }
}

void sdr_waterfall_scale(t48_surface *s, int x, int y, int w, int h, long long center, long long span)
{
    long long low = center - span / 2, high = center + span / 2;
    long long step = sdr_nice_step(span, w);
    char b[24];

    t48_fill(s, x, y, w, h, TH->bg);
    for (long long f = (low / step) * step; f <= high; f += step) {
        int xx = x + (int)((double)(f - low) * w / (double)span);
        if (xx < x || xx > x + w - 1) continue;
        t48_fill(s, xx, y + h - 6, 1, 6, TH->line);
        sdr_fmt_mhz(b, sizeof b, f);
        if (xx + 26 < x + w)
            t48_text(s, xx + 2, y, &t48_font_tiny, TH->faint, b);
    }
}

int sdr_waterfall_stale(const sdr_waterfall *wf, const sdr_spectrum *sp, int w, long long vc, long long vs)
{
    return w != wf->w || sp->bins != wf->bins || vc != wf->center || vs != wf->span || wf->serial < 0;
}

/* Renders whatever rows are new, then copies the visible picture to the
 * screen. The rows are kept rendered, so a new frame costs one row of work
 * and a copy, not the whole waterfall. */
int sdr_waterfall_draw(sdr_waterfall *wf, sdr_spectrum *sp, t48_surface *s, int x0, int y0, int w, int h,
                       long long vc, long long vs, int *configured)
{
    long long sc, ss;
    int bins, ok;
    int have = 0, head = 0, serial = 0;
    uint8_t *rows = NULL;

    if (w > SDR_WF_MAX_W) w = SDR_WF_MAX_W;
    pthread_mutex_lock(&sp->lock);
    sc = sp->center_hz;
    ss = sp->span_hz;
    have = sp->have;
    head = sp->head;
    bins = sp->bins;
    serial = sp->serial;
    rows = &sp->rows[0][0];
    ok = sp->config_ok;

    if (vs <= 0) vs = SDR_TOP_HZ;
    if (w != wf->w || bins != wf->bins ||
        vc != wf->center || vs != wf->span) {
        wf->w = w;
        wf->bins = bins;
        wf->center = vc;
        wf->span = vs;
        wf->serial = -1;
    }
    if (bins > 0 && ss > 0 && (bins != wf->bm_bins || w != wf->bm_w ||
        vc != wf->bm_vc || vs != wf->bm_vs ||
        sc != wf->bm_sc || ss != wf->bm_ss)) {
        double low = (double)vc - (double)vs / 2.0;
        double src_low = (double)sc - (double)ss / 2.0;
        double step = (double)bins * (double)vs / ((double)ss * w);
        double off = (low - src_low) * (double)bins / (double)ss;
        for (int xx = 0; xx < w && xx < SDR_WF_MAX_W; xx++) {
            int b = (int)(off + xx * step);
            wf->bin_map[xx] = (b < 0 || b >= bins) ? -1 : b;
        }
        wf->bm_bins = bins;
        wf->bm_w = w;
        wf->bm_vc = vc;
        wf->bm_vs = vs;
        wf->bm_sc = sc;
        wf->bm_ss = ss;
    }
    if (configured) *configured = ok;
    if (!ok || !have || bins <= 0 || ss <= 0) {
        pthread_mutex_unlock(&sp->lock);
        return 0;
    }

    if (wf->serial < 0 || serial < wf->serial || serial - wf->serial > h) {
        int nr = have < h ? have : h;
        for (int k = 0; k < nr; k++) {
            int row = head - 1 - k;
            if (row < 0) row += SDR_ROWS;
            wf_row_map(wf, row, rows + (size_t)row * SDR_MAX_BINS,
                       sp->row_bins[row], sp->row_center[row],
                       sp->row_span[row], sc, ss, vc, vs, bins, w);
        }
        wf->serial = serial;
    } else if (serial > wf->serial) {
        int nnew = serial - wf->serial;
        for (int k = 0; k < nnew; k++) {
            int row = head - 1 - k;
            if (row < 0) row += SDR_ROWS;
            wf_row(wf, row, rows + (size_t)row * SDR_MAX_BINS, bins, w);
        }
        wf->serial = serial;
    }
    pthread_mutex_unlock(&sp->lock);

    for (int yy = 0; yy < h; yy++) {
        int row = head - 1 - yy;
        if (row < 0) row += SDR_ROWS;
        if (yy >= have) {
            row = head - have;             /* the first row, until the ring fills */
            if (row < 0) row += SDR_ROWS;
        }
        memcpy(s->px + (size_t)(y0 + yy) * s->stride + x0, wf->px[row],
               (size_t)w * sizeof(uint32_t));
    }
    return 1;
}
