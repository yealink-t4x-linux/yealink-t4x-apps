// SPDX-License-Identifier: AGPL-3.0-or-later
/* picture: a JPEG made into a box of screen pixels. Decoded at 1/2, 1/4 or
 * 1/8 of its size where that is still as big as the box (much less work for
 * the phone than decoding all of it), then fitted whole with black bars or,
 * with crop, filling the box with its edges cut off. */
#ifndef PICTURE_H
#define PICTURE_H

#include <stddef.h>
#include <stdint.h>

typedef struct picture picture;

picture *picture_new(void);
void picture_free(picture *p);
/* Into out (bw x bh pixels, 0x00RRGGBB). 0, with the JPEG's own size in *w,
 * *h and the decoding scale in *scale (0 whole, 1 a half, 2 a quarter, 3 an
 * eighth); or -1 with a few words for the screen in err. */
int picture_make(picture *p, const unsigned char *jpg, size_t len, uint32_t *out, int bw, int bh, int crop,
                 int *w, int *h, int *scale, char *err, size_t errn);

#endif
