// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * audio.c: where the receiver's sound goes: the sink the SDR session
 * (lib/sdr) plays into. The session decodes the Opus stream at 16 kHz mono,
 * the one format the sound ring takes (t48_sound_rate), and hands each
 * packet's samples here, after the levels from its header.
 *
 * Called on the session's thread. Nothing here waits for room in the ring;
 * samples it cannot take are lost and counted, because the network must not
 * stop for the loudspeaker. Volume is 0 to 16 and scales the samples; a mute
 * stops the writes. Both are read under the lock, and the waterfall does not
 * care either way.
 *
 * No reading of power or noise (the receiver's -999) leaves have_power 0 and
 * the S-meter shows nothing. No sound service (an older shell, or no
 * permission) leaves the counters moving but writes nothing: the app is
 * silent and the waterfall carries on.
 */
#include <stdint.h>
#include <string.h>
#include "app.h"

#define RATE 16000              /* the sound ring's rate, and the decode rate */
#define FULL 16                 /* volume that leaves the samples untouched */
#define MAX_FRAME 5760

#if T48_API_LEVEL >= 4
static int16_t mono[MAX_FRAME];
static int lost;                /* samples the ring could not take */
#endif

int audio_init(audio *a)
{
    if (pthread_mutex_init(&a->lock, NULL)) return -1;
    a->open = 0;
    a->muted = 0;
    a->volume = FULL;
    a->have_power = 0;
    a->power_db = 0.0f;
    a->noise_db = 0.0f;
    a->dry = 0;
    a->packets = 0;
#if T48_API_LEVEL >= 4
    lost = 0;
    if (t48_sound_open() == 0) a->open = 1;
#endif
    return 0;
}

/* The session has been stopped before this, so the ring is no longer in use. */
void audio_close(audio *a)
{
#if T48_API_LEVEL >= 4
    if (a->open) {
        t48_sound_close();
        a->open = 0;
    }
#endif
    pthread_mutex_destroy(&a->lock);
}

static void level(void *ctx, int have, float power, float noise)
{
    audio *a = ctx;
    pthread_mutex_lock(&a->lock);
    a->packets++;
    a->power_db = power;
    a->noise_db = noise;
    a->have_power = have;
    pthread_mutex_unlock(&a->lock);
}

static void pcm(void *ctx, const int16_t *in, int got)
{
#if T48_API_LEVEL >= 4
    audio *a = ctx;
    int muted, volume, i, put;
    if (got > MAX_FRAME) got = MAX_FRAME;
    pthread_mutex_lock(&a->lock);
    muted = a->muted;
    volume = a->volume;
    pthread_mutex_unlock(&a->lock);
    for (i = 0; i < got; i++)
        mono[i] = (int16_t)((in[i] * volume) / FULL);
    if (muted) return;
    put = t48_sound_put(mono, got);
    pthread_mutex_lock(&a->lock);
    if (put >= 0 && put < got) lost += got - put;
    if (a->open) a->dry = (int)t48_sound_dry() + lost;
    else a->dry = lost;
    pthread_mutex_unlock(&a->lock);
#else
    (void)ctx; (void)in; (void)got;
#endif
}

sdr_sink audio_sink(audio *a)
{
    sdr_sink s = {a, RATE, pcm, level};
    return s;
}

void audio_set_volume(audio *a, int volume)
{
    if (volume < 0) volume = 0;
    if (volume > FULL) volume = FULL;
    pthread_mutex_lock(&a->lock);
    a->volume = volume;
    pthread_mutex_unlock(&a->lock);
}

void audio_set_mute(audio *a, int muted)
{
    pthread_mutex_lock(&a->lock);
    a->muted = muted ? 1 : 0;
    pthread_mutex_unlock(&a->lock);
}
