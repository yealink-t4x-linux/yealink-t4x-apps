/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ubersdr.h: between the UberSDR service's two files.
 */
#ifndef SDR_UBERSDR_H
#define SDR_UBERSDR_H
#include "sdr.h"
/* One frame from the spectrum socket: the gzipped JSON config, or a SPEC frame. */
void ubersdr_spectrum_frame(sdr_spectrum *s, const unsigned char *data, size_t len);
#endif
