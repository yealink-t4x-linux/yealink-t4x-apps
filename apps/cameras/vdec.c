// SPDX-License-Identifier: AGPL-3.0-or-later
/* vdec: FFmpeg's H.264 decoder, one thread, then YUV 4:2:0 to 0x00RRGGBB
 * (BT.601, as cameras send it) fitted to the box by taking the nearest
 * pixel, in one pass. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include "vdec.h"

struct vdec {
    AVCodecContext *ctx;
    AVPacket *pkt;
    AVFrame *frame;
    int deblock;
    /* the layout last worked out */
    int fw, fh, bw, bh, crop, pw, ph, ox, oy;
    int *xmap, *ymap;
};

static int ty[256], trv[256], tgu[256], tgv[256], tbu[256];
static uint8_t clip8[1024];
static int tables_made;

static void tables(void)
{
    for (int i = 0; i < 256; i++) {
        ty[i] = 298 * (i - 16) + 128;
        trv[i] = 409 * (i - 128);
        tgu[i] = -100 * (i - 128);
        tgv[i] = -208 * (i - 128);
        tbu[i] = 516 * (i - 128);
    }
    for (int i = 0; i < 1024; i++) {
        int c = i - 384;
        clip8[i] = c < 0 ? 0 : c > 255 ? 255 : c;
    }
    tables_made = 1;
}

static int open_codec(vdec *v)
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return -1;
    v->ctx = avcodec_alloc_context3(codec);
    if (!v->ctx) return -1;
    v->ctx->thread_count = 1;
    v->ctx->flags &= ~AV_CODEC_FLAG_OUTPUT_CORRUPT;   /* nothing until a key picture */
    v->ctx->skip_loop_filter = v->deblock ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    return avcodec_open2(v->ctx, codec, NULL);
}

vdec *vdec_new(int deblock)
{
    if (!tables_made) tables();   /* the first call comes before any thread uses them */
    av_log_set_level(AV_LOG_QUIET);
    vdec *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->deblock = deblock;
    v->pkt = av_packet_alloc();
    v->frame = av_frame_alloc();
    if (!v->pkt || !v->frame || open_codec(v) < 0) return NULL;
    return v;
}

void vdec_free(vdec *v)
{
    if (!v) return;
    avcodec_free_context(&v->ctx);
    av_packet_free(&v->pkt);
    av_frame_free(&v->frame);
    free(v->xmap);
    free(v->ymap);
    free(v);
}

void vdec_reset(vdec *v)
{
    avcodec_free_context(&v->ctx);
    open_codec(v);
}

static int layout(vdec *v, int fw, int fh, int bw, int bh, int crop)
{
    if (fw == v->fw && fh == v->fh && bw == v->bw && bh == v->bh && crop == v->crop) return 0;
    double kx = (double)bw / fw, ky = (double)bh / fh, k = crop ? (kx > ky ? kx : ky) : (kx < ky ? kx : ky);
    int pw = crop ? bw : (int)(fw * k + 0.5), ph = crop ? bh : (int)(fh * k + 0.5);
    if (pw > bw) pw = bw;
    if (ph > bh) ph = bh;
    if (pw < 1 || ph < 1) return -1;
    int *xm = realloc(v->xmap, pw * sizeof *xm), *ym = realloc(v->ymap, ph * sizeof *ym);
    if (!xm || !ym) return -1;
    v->xmap = xm, v->ymap = ym;
    /* the part of the picture shown: all of it, or the middle when cropping */
    double sw = pw / k, sh = ph / k, sx0 = (fw - sw) / 2, sy0 = (fh - sh) / 2;
    for (int x = 0; x < pw; x++) {
        int sx = (int)(sx0 + (x + 0.5) / k);
        xm[x] = sx < 0 ? 0 : sx >= fw ? fw - 1 : sx;
    }
    for (int y = 0; y < ph; y++) {
        int sy = (int)(sy0 + (y + 0.5) / k);
        ym[y] = sy < 0 ? 0 : sy >= fh ? fh - 1 : sy;
    }
    v->fw = fw, v->fh = fh, v->bw = bw, v->bh = bh, v->crop = crop;
    v->pw = pw, v->ph = ph, v->ox = (bw - pw) / 2, v->oy = (bh - ph) / 2;
    return 0;
}

int vdec_picture(vdec *v, const uint8_t *au, size_t len, uint32_t *out, int bw, int bh, int crop, int *w, int *h,
                 char *err, size_t errn)
{
    if (!v->ctx) { snprintf(err, errn, "Decoder would not start"); return -1; }
    v->pkt->data = (uint8_t *)au;
    v->pkt->size = (int)len;
    int r = avcodec_send_packet(v->ctx, v->pkt);
    if (r < 0 && r != AVERROR(EAGAIN) && r != AVERROR_INVALIDDATA) { snprintf(err, errn, "Decoding failed"); return -1; }
    r = avcodec_receive_frame(v->ctx, v->frame);
    if (r == AVERROR(EAGAIN) || r == AVERROR_INVALIDDATA) return 0;
    if (r < 0) { snprintf(err, errn, "Decoding failed"); return -1; }
    AVFrame *f = v->frame;
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) { snprintf(err, errn, "Stream not 4:2:0"); return -1; }
    *w = f->width, *h = f->height;
    if (layout(v, f->width, f->height, bw, bh, crop) < 0) { snprintf(err, errn, "Picture too small"); return -1; }
    for (int y = 0; y < v->oy; y++) memset(out + (size_t)y * bw, 0, bw * 4);
    for (int y = v->oy + v->ph; y < bh; y++) memset(out + (size_t)y * bw, 0, bw * 4);
    for (int y = 0; y < v->ph; y++) {
        int sy = v->ymap[y];
        const uint8_t *py = f->data[0] + (size_t)sy * f->linesize[0];
        const uint8_t *pu = f->data[1] + (size_t)(sy >> 1) * f->linesize[1];
        const uint8_t *pv = f->data[2] + (size_t)(sy >> 1) * f->linesize[2];
        uint32_t *d = out + (size_t)(v->oy + y) * bw;
        if (v->ox) { memset(d, 0, v->ox * 4); memset(d + v->ox + v->pw, 0, (bw - v->ox - v->pw) * 4); }
        d += v->ox;
        const int *xm = v->xmap;
        for (int x = 0; x < v->pw; x++) {
            int sx = xm[x], u = pu[sx >> 1], vv = pv[sx >> 1], l = ty[py[sx]];
            d[x] = (uint32_t)clip8[((l + trv[vv]) >> 8) + 384] << 16 | clip8[((l + tgu[u] + tgv[vv]) >> 8) + 384] << 8 |
                   clip8[((l + tbu[u]) >> 8) + 384];
        }
    }
    return 1;
}
