/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ubersdr_spectrum: UberSDR's spectrum socket. It reads what
 * /ws/user-spectrum sends and keeps it in the store (sdr.h) for a waterfall
 * to draw, independent of any screen. Moved here from the UberSDR app.
 *
 * Two kinds of frame arrive. The first is the config: a gzip-compressed JSON
 * object, or the same object as plain text, carrying binCount, binBandwidth
 * and centerFreq. Later configs follow a zoom or a pan. The rest are binary
 * SPEC frames, little endian: "SPEC", version 1, flags, u64 timestamp, u64
 * frequency, then the bins. Flags 1 and 2 are float32 full and delta, flags 3
 * and 4 are uint8 full and delta. A delta carries a u16 count, then count
 * pairs of u16 index and value.
 *
 * A value is a dB level stored as value - 256, so a full uint8 frame can be
 * copied straight in; floats are converted to the same form. Full frames set
 * the current bins; deltas change them in place; either way one row a frame
 * goes into the ring. A bin count change starts the ring again.
 *
 * The current bins are the store's working row (s->cur), the service's
 * alone. Everything is changed under s->lock, and a frame with a fault changes
 * nothing but s->error, so a bad frame never leaves a half-written row.
 */
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "sdr.h"
#include "ubersdr.h"

#define CONFIG_MAX (64 * 1024)


static void set_error(sdr_spectrum *s, const char *msg)     /* lock held */
{
    snprintf(s->error, sizeof s->error, "%s", msg);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static float rd_f32(const uint8_t *p)
{
    uint32_t bits = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

/* a dB level as the ring stores it: value - 256, clamped to a byte */
static uint8_t db_byte(float db)
{
    double v = (double)db + 256.0;
    if (!(v > 0.0)) return 0;           /* also catches NaN */
    if (v >= 255.0) return 255;
    return (uint8_t)(v + 0.5);
}

/* one row from the current bins; lock held, s->bins already valid */
static void push_row(sdr_spectrum *s)
{
    int n = s->bins;
    if (n <= 0) return;
    if (n > SDR_MAX_BINS) n = SDR_MAX_BINS;
    {
        /* radiod sends FFT order: the positive half then the negative half.
         * The screen wants low to high, so rotate by half the bins. */
        int half = n / 2;
        for (int i = 0; i < n; i++)
            s->rows[s->head][i] = s->cur[(i + half) % n];
    }
    s->row_center[s->head] = s->center_hz;
    s->row_span[s->head] = s->span_hz;
    s->row_bins[s->head] = n;
    s->head = (s->head + 1) % SDR_ROWS;
    if (s->have < SDR_ROWS) s->have++;
    s->serial++;
}

/* gzip to a NUL-terminated buffer; 0 on success */
static int gunzip(const unsigned char *in, size_t len, char **out, size_t *outlen)
{
    z_stream z;
    unsigned char *buf;
    size_t cap = 4096, used = 0;
    int ret;

    if (len > INT_MAX) return -1;
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) return -1;
    buf = malloc(cap + 1);
    if (!buf) {
        inflateEnd(&z);
        return -1;
    }
    z.next_in = (unsigned char *)in;
    z.avail_in = (uInt)len;
    for (;;) {
        if (used == cap) {
            unsigned char *big;
            size_t ncap = cap * 2;
            if (cap >= CONFIG_MAX) {
                free(buf);
                inflateEnd(&z);
                return -1;
            }
            big = realloc(buf, ncap + 1);
            if (!big) {
                free(buf);
                inflateEnd(&z);
                return -1;
            }
            buf = big;
            cap = ncap;
        }
        z.next_out = buf + used;
        z.avail_out = (uInt)(cap - used);
        ret = inflate(&z, Z_NO_FLUSH);
        used = cap - z.avail_out;
        if (ret == Z_STREAM_END) break;
        if (ret == Z_OK) continue;
        if (ret == Z_BUF_ERROR && z.avail_out == 0) continue;
        free(buf);
        inflateEnd(&z);
        return -1;
    }
    inflateEnd(&z);
    buf[used] = 0;
    *out = (char *)buf;
    *outlen = used;
    return 0;
}

/* the four numbers in a config object. 0: a config, 1: not one, 2: a bad one,
 * with a reason in err. */
static int config_parse(const char *t, const char *e, int *bins, double *bin_hz,
                        long long *center, long long *span, char *err, size_t errn)
{
    const char *p, *type;
    double v, bw = 0.0;
    int n, capped = 0;

    type = t48_json_get(t, e, "type");
    if (type) {
        char ty[16];
        if (t48_json_str(type, e, ty, sizeof ty) && strcmp(ty, "config")) return 1;
    }

    p = t48_json_get(t, e, "binCount");
    if (!t48_json_num(p, e, &v) || !isfinite(v) || v < 1.0) {
        snprintf(err, errn, "config: no bin count");
        return 2;
    }
    if (v > SDR_MAX_BINS) {
        n = SDR_MAX_BINS;
        capped = 1;
    } else {
        n = (int)llround(v);
        if (n < 1) n = 1;
    }

    p = t48_json_get(t, e, "binBandwidth");
    if (t48_json_num(p, e, &v) && isfinite(v) && v > 0.0 && v < 1e12) bw = v;

    p = t48_json_get(t, e, "centerFreq");
    if (!t48_json_num(p, e, &v) || !isfinite(v) || v < -1e15 || v > 1e15) {
        snprintf(err, errn, "config: no centre");
        return 2;
    }
    *center = llround(v);

    if (bw > 0.0) {
        *span = llround((double)n * bw);
    } else {
        p = t48_json_get(t, e, "totalBandwidth");
        if (t48_json_num(p, e, &v) && isfinite(v) && v > 0.0 && v < 1e15) {
            *span = llround(v);
            bw = (double)*span / (double)n;     /* keep bins and Hz consistent */
        } else {
            *span = 0;
        }
    }
    if (capped) snprintf(err, errn, "config: %d bins, capped", SDR_MAX_BINS);
    else err[0] = 0;
    *bins = n;
    *bin_hz = bw;
    return 0;
}

static void config_apply(sdr_spectrum *s, int bins, double bin_hz, long long center,
                         long long span, const char *warn)
{
    pthread_mutex_lock(&s->lock);
    if (s->bins != bins) {
        /* a new width needs a fresh full frame before deltas make sense; the
         * rows already in the ring remember their own width and are rescaled */
        s->cur_valid = 0;
        s->cur_count = 0;
    }
    s->bins = bins;
    s->bin_hz = bin_hz;
    s->center_hz = center;
    s->span_hz = span;
    s->config_ok = 1;
    if (warn && warn[0]) set_error(s, warn);
    else s->error[0] = 0;
    pthread_mutex_unlock(&s->lock);
}

static void config_message(sdr_spectrum *s, const char *t, size_t len)
{
    char err[64];
    int bins;
    double bin_hz;
    long long center, span;
    int rc;

    rc = config_parse(t, t + len, &bins, &bin_hz, &center, &span, err, sizeof err);
    if (rc == 1) return;                        /* some other message */
    if (rc == 2) {
        pthread_mutex_lock(&s->lock);
        set_error(s, err);
        pthread_mutex_unlock(&s->lock);
        return;
    }
    config_apply(s, bins, bin_hz, center, span, err);
}

static void spec_frame(sdr_spectrum *s, const uint8_t *d, size_t len)
{
    char err[64] = "", warn[64] = "";
    const uint8_t *p = d + 22;
    size_t n, cap, i;
    int view, flags, count;

    if (len < 22) {
        pthread_mutex_lock(&s->lock);
        set_error(s, "short frame");
        pthread_mutex_unlock(&s->lock);
        return;
    }
    if (d[4] != 1) {
        pthread_mutex_lock(&s->lock);
        set_error(s, "bad SPEC version");
        pthread_mutex_unlock(&s->lock);
        return;
    }
    flags = d[5];

    pthread_mutex_lock(&s->lock);
    if (!s->config_ok) {
        /* without the config there is no centre or span to draw it against */
        pthread_mutex_unlock(&s->lock);
        return;
    }
    view = s->bins;

    if (flags == 1 || flags == 3) {
        /* full: every bin at once */
        if (flags == 1) {
            if ((len - 22) % 4) {
                snprintf(err, sizeof err, "short frame");
                goto bad;
            }
            n = (len - 22) / 4;
        } else {
            n = len - 22;
        }
        if (n < 1) {
            snprintf(err, sizeof err, "empty frame");
            goto bad;
        }
        cap = n > SDR_MAX_BINS ? SDR_MAX_BINS : n;
        if (n > SDR_MAX_BINS)
            snprintf(warn, sizeof warn, "frame over %d bins", SDR_MAX_BINS);
        if (view == 0) {
            /* no config yet: take the width from the frame */
            view = (int)cap;
            s->bins = view;
        } else if (n != (size_t)view && !warn[0]) {
            snprintf(warn, sizeof warn, "frame has %d bins, %d expected", (int)n, view);
        }
        if (!s->cur_valid || s->cur_count != view) {
            memset(s->cur, 0, sizeof s->cur);
            s->cur_valid = 1;
            s->cur_count = view;
        }
        cap = (size_t)view < cap ? (size_t)view : cap;
        if (flags == 1) {
            for (i = 0; i < cap; i++) s->cur[i] = db_byte(rd_f32(p + i * 4));
        } else {
            memcpy(s->cur, p, cap);
        }
        push_row(s);
    } else if (flags == 2 || flags == 4) {
        /* delta: count pairs of index and value */
        size_t step = flags == 2 ? 6 : 3;
        if (len < 24) {
            snprintf(err, sizeof err, "short delta");
            goto bad;
        }
        count = rd16(p);
        if (24 + (size_t)count * step > len) {
            snprintf(err, sizeof err, "delta overruns the frame");
            goto bad;
        }
        if (view <= 0 || !s->cur_valid || s->cur_count != view) {
            snprintf(err, sizeof err, "delta before a full frame");
            goto bad;
        }
        /* check every index before changing anything */
        for (i = 0; i < (size_t)count; i++) {
            if (rd16(p + 2 + i * step) >= (uint16_t)view) {
                snprintf(err, sizeof err, "delta index out of range");
                goto bad;
            }
        }
        for (i = 0; i < (size_t)count; i++) {
            unsigned idx = rd16(p + 2 + i * step);
            const uint8_t *v = p + 2 + i * step + 2;
            s->cur[idx] = flags == 2 ? db_byte(rd_f32(v)) : v[0];
        }
        push_row(s);
    } else {
        snprintf(err, sizeof err, "unknown flags");
        goto bad;
    }

    if (warn[0]) set_error(s, warn);
    else s->error[0] = 0;
    pthread_mutex_unlock(&s->lock);
    return;

bad:
    set_error(s, err);
    pthread_mutex_unlock(&s->lock);
}

void ubersdr_spectrum_frame(sdr_spectrum *s, const unsigned char *data, size_t len)
{
    if (!s || !data || !len) return;

    if (len >= 4 && !memcmp(data, "SPEC", 4)) {
        spec_frame(s, data, len);
        return;
    }
    if (len >= 2 && data[0] == 0x1f && data[1] == 0x8b) {
        char *text;
        size_t tlen;
        if (gunzip(data, len, &text, &tlen) != 0) {
            pthread_mutex_lock(&s->lock);
            set_error(s, "bad gzip config");
            pthread_mutex_unlock(&s->lock);
            return;
        }
        config_message(s, text, tlen);
        free(text);
        return;
    }
    {
        size_t i = 0;
        while (i < len && (data[i] == ' ' || data[i] == '\t' ||
                           data[i] == '\r' || data[i] == '\n'))
            i++;
        if (i < len && data[i] == '{') {
            char *text = malloc(len + 1);
            if (!text) {
                pthread_mutex_lock(&s->lock);
                set_error(s, "no memory");
                pthread_mutex_unlock(&s->lock);
                return;
            }
            memcpy(text, data, len);
            text[len] = 0;
            config_message(s, text, len);
            free(text);
            return;
        }
    }

    pthread_mutex_lock(&s->lock);
    set_error(s, "not a spectrum frame");
    pthread_mutex_unlock(&s->lock);
}
