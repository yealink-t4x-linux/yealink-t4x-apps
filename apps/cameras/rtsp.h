// SPDX-License-Identifier: AGPL-3.0-or-later
/* rtsp: a camera's H.264 stream over RTSP, with RTP carried in the RTSP
 * connection itself (TCP, interleaved), Basic or Digest login from
 * user:password@ in the address. Gives whole pictures (access units) as
 * Annex B: start codes before each NAL unit, ready for a decoder. One per
 * camera, used by one thread. */
#ifndef RTSP_H
#define RTSP_H

#include <stddef.h>
#include <stdint.h>

typedef struct rtsp rtsp;

rtsp *rtsp_new(const char *url);
void rtsp_free(rtsp *r);
/* Connect, DESCRIBE, SETUP the video, PLAY. 0, or -1 with a few words in err. */
int rtsp_start(rtsp *r, char *err, size_t errn);
/* The SPS and PPS the camera described (Annex B), or len 0 if it gave none. */
const uint8_t *rtsp_params(const rtsp *r, size_t *len);
/* The next picture: 0 with *au, *len (good until the next call, with zeroed
 * room after it for a decoder), or -1 with a few words in err. */
int rtsp_next(rtsp *r, const uint8_t **au, size_t *len, char *err, size_t errn);
/* TEARDOWN and close. */
void rtsp_stop(rtsp *r);
/* From another thread: wake an rtsp_start or rtsp_next waiting on the network, which then fails. */
void rtsp_abort(rtsp *r);
/* The address without any password in it, for the log. */
const char *rtsp_where(const rtsp *r);

#endif
