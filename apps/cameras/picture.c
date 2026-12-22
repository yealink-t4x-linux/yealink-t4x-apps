// SPDX-License-Identifier: AGPL-3.0-or-later
/* picture: JPEG to screen pixels with ChaN's TJpgDec (tjpgd/), then fitted to
 * a box by taking the nearest pixel. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "picture.h"
#include "tjpgd/tjpgd.h"

#define POOL 32768   /* TJpgDec's working memory, with its fast Huffman tables */

struct picture {
    unsigned char pool[POOL];
    uint32_t *dec;              /* the JPEG at the chosen scale */
    size_t deccap;
    int dw, dh;
    const unsigned char *src;   /* what is left of the JPEG */
    size_t left;
};

picture *picture_new(void) { return calloc(1, sizeof(picture)); }

void picture_free(picture *p)
{
    if (p) free(p->dec);
    free(p);
}

static size_t take(JDEC *jd, uint8_t *buf, size_t n)
{
    picture *p = jd->device;
    if (n > p->left) n = p->left;
    if (buf) memcpy(buf, p->src, n);
    p->src += n;
    p->left -= n;
    return n;
}

static int put(JDEC *jd, void *bitmap, JRECT *r)
{
    picture *p = jd->device;
    const uint8_t *s = bitmap;
    int w = r->right - r->left + 1;
    for (int y = r->top; y <= r->bottom; y++) {
        if (y >= p->dh) break;
        uint32_t *d = p->dec + (size_t)y * p->dw + r->left;
        for (int x = 0; x < w; x++, s += 3)
            if (r->left + x < p->dw) d[x] = (uint32_t)s[0] << 16 | s[1] << 8 | s[2];
    }
    return 1;
}

int picture_make(picture *p, const unsigned char *jpg, size_t len, uint32_t *out, int bw, int bh, int crop,
                 int *w, int *h, int *scale, char *err, size_t errn)
{
    JDEC jd;
    p->src = jpg;
    p->left = len;
    JRESULT r = jd_prepare(&jd, take, p->pool, POOL, p);
    if (r != JDR_OK) {
        snprintf(err, errn, r == JDR_FMT3 ? "JPEG kind not supported" : "Broken JPEG");
        return -1;
    }
    int W = jd.width, H = jd.height;
    *w = W;
    *h = H;
    /* how much the picture shrinks: k screen pixels to one of the JPEG's */
    double kx = (double)bw / W, ky = (double)bh / H;
    double k = crop ? (kx > ky ? kx : ky) : (kx < ky ? kx : ky);
    int s = 0;
    while (s < 3 && (double)(2 << s) * k <= 1.0) s++;
    *scale = s;
    p->dw = W >> s;
    p->dh = H >> s;
    if (p->dw < 1 || p->dh < 1) { snprintf(err, errn, "Picture too small"); return -1; }
    size_t need = (size_t)(p->dw + 1) * (p->dh + 1);
    if (need > p->deccap) {
        uint32_t *d = realloc(p->dec, need * sizeof *d);
        if (!d) { snprintf(err, errn, "Picture too big"); return -1; }
        p->dec = d;
        p->deccap = need;
    }
    r = jd_decomp(&jd, put, (uint8_t)s);
    if (r != JDR_OK) { snprintf(err, errn, "Broken JPEG"); return -1; }

    /* the part of the decoded picture shown, and where it goes in the box */
    int pw, ph, ox, oy, sx0 = 0, sy0 = 0, sw = p->dw, sh = p->dh;
    if (crop) {
        pw = bw, ph = bh, ox = oy = 0;
        double kd = k * (1 << s);   /* screen pixels to one decoded pixel */
        sw = (int)(bw / kd + 0.5), sh = (int)(bh / kd + 0.5);
        if (sw > p->dw) sw = p->dw;
        if (sh > p->dh) sh = p->dh;
        sx0 = (p->dw - sw) / 2, sy0 = (p->dh - sh) / 2;
    } else {
        pw = (int)(W * k + 0.5), ph = (int)(H * k + 0.5);
        if (pw > bw) pw = bw;
        if (ph > bh) ph = bh;
        if (pw < 1) pw = 1;
        if (ph < 1) ph = 1;
        ox = (bw - pw) / 2, oy = (bh - ph) / 2;
    }
    if (!crop) {
        for (int y = 0; y < oy; y++) memset(out + (size_t)y * bw, 0, bw * 4);
        for (int y = oy + ph; y < bh; y++) memset(out + (size_t)y * bw, 0, bw * 4);
    }
    unsigned stepx = (unsigned)(((unsigned long long)sw << 16) / pw), stepy = (unsigned)(((unsigned long long)sh << 16) / ph);
    for (int y = 0; y < ph; y++) {
        uint32_t *d = out + (size_t)(oy + y) * bw;
        if (ox) { memset(d, 0, ox * 4); memset(d + ox + pw, 0, (bw - ox - pw) * 4); }
        const uint32_t *srow = p->dec + (size_t)(sy0 + ((y * stepy + stepy / 2) >> 16)) * p->dw + sx0;
        unsigned fx = stepx / 2;
        d += ox;
        for (int x = 0; x < pw; x++, fx += stepx) d[x] = srow[fx >> 16];
    }
    return 0;
}
