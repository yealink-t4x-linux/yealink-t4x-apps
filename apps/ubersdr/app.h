/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ubersdr: the shared types and the interfaces between the parts.
 * The receiver does the DSP; this app is the client.
 */
#ifndef UBERSDR_APP_H
#define UBERSDR_APP_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include "t48.h"
#include "sdr.h"

#define UBER_UA "t48s-ubersdr/0.1"

/* ---------- the receiver: the SDR library (lib/sdr/sdr.h) ---------- */
/* The spectrum store, the waterfall, the tuner and the UberSDR session are
 * shared with other apps there; what is left here is this app's own. */

/* ---------- the audio: the sink the session plays into ---------- */

typedef struct audio {
    pthread_mutex_t lock;
    int open;               /* the sound ring is open */
    int muted;
    int volume;             /* 0 to 16 */
    int have_power;
    float power_db;         /* from the audio header */
    float noise_db;
    int dry;                /* times the ring ran out, for the log */
    int packets;
} audio;

int audio_init(audio *a);
void audio_close(audio *a);
/* Where the session's sound and levels go: the phone's sound ring, at its
 * 16 kHz, with this app's volume and mute. */
sdr_sink audio_sink(audio *a);
void audio_set_volume(audio *a, int volume);
void audio_set_mute(audio *a, int muted);

#endif
