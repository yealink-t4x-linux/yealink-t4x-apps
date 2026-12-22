// SPDX-License-Identifier: AGPL-3.0-or-later
/* vdec: H.264 pictures to screen pixels, with FFmpeg's decoder (the
 * Makefile builds it). Each picture is fitted to a box as picture.c fits a
 * JPEG: whole with black bars, or with crop filling the box. */
#ifndef VDEC_H
#define VDEC_H

#include <stddef.h>
#include <stdint.h>

typedef struct vdec vdec;

/* deblock 0 skips H.264's deblocking filter: faster, blockier */
vdec *vdec_new(int deblock);
void vdec_free(vdec *v);
/* One whole picture (Annex B, with zeroed room after it). 1 with the
 * picture in out (bw x bh) and its own size in *w, *h; 0 when it gave no
 * picture yet; -1 with a few words in err. */
int vdec_picture(vdec *v, const uint8_t *au, size_t len, uint32_t *out, int bw, int bh, int crop, int *w, int *h,
                 char *err, size_t errn);
/* Forget everything: the next stream starts afresh. */
void vdec_reset(vdec *v);

#endif
