// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * sound.c: Doom's sound effects through libt48's sound ring.
 *
 * i_sound.c asks a sound module to start, stop and mix effects; this is that
 * module. Effects are DMX lumps: an 8-byte header (format 3, a rate, a
 * length), then the samples, which Chocolate Doom and this code take from
 * 24 bytes in and 32 bytes from the end.
 *
 * The ring is filled to about 640 samples (40 ms) whenever there is room, so
 * the loudspeaker has something waiting between frames without adding a
 * noticeable delay to a shot. Music is not played at all.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "deh_str.h"
#include "i_sound.h"
#include "m_argv.h"
#include "w_wad.h"
#include "z_zone.h"
#include "t48.h"
#include "sound.h"

#define RATE 16000
#define CHANNELS 16
#define TARGET 960        /* samples kept waiting in the ring: 60 ms */
#define BLOCK 1024

typedef struct {
    int16_t *samples;     /* at RATE */
    int len;
} cached_t;

typedef struct {
    const int16_t *samples;
    int len;
    int pos;              /* 16.16 */
    int vol;              /* 0 to 127 */
    int active;
} channel_t;

/* i_sound.c configures these and expects a sound module to hold them */
int use_libsamplerate = 0;
float libsamplerate_scale = 1.0f;

static channel_t channels[CHANNELS];
static int16_t mixbuf[BLOCK];
static int sound_open;

/* ---------- the ring ---------- */

void sound_feed(void)
{
    int queued, want;

    if (!sound_open) return;
    queued = t48_sound_queued();
    want = TARGET - queued;
    if (want <= 0) return;
    if (want > BLOCK) want = BLOCK;

    memset(mixbuf, 0, (size_t)want * sizeof mixbuf[0]);
    for (int c = 0; c < CHANNELS; c++) {
        channel_t *ch = &channels[c];
        if (!ch->active) continue;
        for (int i = 0; i < want; i++) {
            int at = ch->pos >> 16;
            int32_t v;
            if (at >= ch->len) { ch->active = 0; break; }
            v = mixbuf[i] + (int32_t)ch->samples[at] * ch->vol / 127;
            mixbuf[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            ch->pos += 65536;
        }
    }
    t48_sound_put(mixbuf, want);
}

/* ---------- effects ---------- */

static void *cache_sfx(sfxinfo_t *sfxinfo)
{
    int lumpnum = sfxinfo->lumpnum;
    unsigned char *data;
    unsigned int lumplen, length, outlen;
    int rate;
    cached_t *c = NULL;
    int16_t *out;
    uint32_t step, pos = 0;

    if (lumpnum < 0) return NULL;
    lumplen = W_LumpLength(lumpnum);
    data = W_CacheLumpNum(lumpnum, PU_STATIC);
    if (!data || lumplen < 8 || data[0] != 3 || data[1] != 0) {
        if (data) W_ReleaseLumpNum(lumpnum);
        return NULL;
    }
    rate = data[2] | data[3] << 8;
    length = data[4] | data[5] << 8 | data[6] << 16 | (unsigned)data[7] << 24;
    if (rate < 1000 || rate > 48000 || length > lumplen - 8 || length <= 48) {
        W_ReleaseLumpNum(lumpnum);
        return NULL;
    }
    /* the same 24 bytes in, 32 from the end, as Chocolate Doom */
    data += 24;
    length -= 32;
    if (length > lumplen - 24) length = lumplen - 24;
    outlen = (unsigned)((uint64_t)length * RATE / (unsigned)rate);
    if (!outlen || !(c = malloc(sizeof *c)) || !(out = malloc((size_t)outlen * sizeof *out))) {
        free(c);
        W_ReleaseLumpNum(lumpnum);
        return NULL;
    }
    step = (uint32_t)(((uint64_t)rate << 16) / RATE);
    for (unsigned i = 0; i < outlen; i++) {
        unsigned at = pos >> 16;
        unsigned frac = pos & 0xffff;
        int a, b;
        if (at + 1 >= length) {
            a = b = (int)data[length - 1] - 128;
        } else {
            a = (int)data[at] - 128;
            b = (int)data[at + 1] - 128;
        }
        out[i] = (int16_t)((a + (((b - a) * (int)frac) >> 16)) * 256);
        pos += step;
    }
    W_ReleaseLumpNum(lumpnum);
    c->samples = out;
    c->len = (int)outlen;
    return c;
}

/* ---------- the sound module ---------- */

static boolean S_Init(boolean use_sfx_prefix)
{
    (void)use_sfx_prefix;
    sound_open = t48_sound_open() == 0;
    if (!sound_open) return false;
    memset(channels, 0, sizeof channels);
    return true;
}

static void S_Shutdown(void)
{
    for (int i = 0; i < 16; i++) channels[i].active = 0;
    if (sound_open) t48_sound_close();
    sound_open = 0;
}

static int S_GetSfxLumpNum(sfxinfo_t *sfxinfo)
{
    char name[10];
    sfxinfo_t *s = sfxinfo->link ? sfxinfo->link : sfxinfo;
    snprintf(name, sizeof name, "ds%s", s->name);
    return W_CheckNumForName(name);
}

static void S_Update(void)
{
    sound_feed();
}

static void S_UpdateSoundParams(int channel, int vol, int sep)
{
    (void)sep;
    if (channel < 0 || channel >= CHANNELS) return;
    channels[channel].vol = vol < 0 ? 0 : vol > 127 ? 127 : vol;
}

static int S_StartSound(sfxinfo_t *sfxinfo, int channel, int vol, int sep)
{
    cached_t *c;

    if (!sound_open || channel < 0 || channel >= CHANNELS) return -1;
    if (!(c = sfxinfo->driver_data) && !(c = cache_sfx(sfxinfo))) return -1;
    sfxinfo->driver_data = c;

    channels[channel].samples = c->samples;
    channels[channel].len = c->len;
    channels[channel].pos = 0;
    channels[channel].vol = vol < 0 ? 0 : vol > 127 ? 127 : vol;
    channels[channel].active = 1;
    S_UpdateSoundParams(channel, vol, sep);
    return channel;
}

static void S_StopSound(int channel)
{
    if (channel >= 0 && channel < CHANNELS) channels[channel].active = 0;
}

static boolean S_SoundIsPlaying(int channel)
{
    return channel >= 0 && channel < CHANNELS && channels[channel].active;
}

static void S_CacheSounds(sfxinfo_t *sounds, int num_sounds)
{
    (void)sounds;
    (void)num_sounds;   /* loaded on first use: the WAD is big enough already */
}

static snddevice_t sound_devices[] = {SNDDEVICE_SB, SNDDEVICE_PCSPEAKER};

sound_module_t DG_sound_module = {
    sound_devices,
    sizeof sound_devices / sizeof *sound_devices,
    S_Init,
    S_Shutdown,
    S_GetSfxLumpNum,
    S_Update,
    S_UpdateSoundParams,
    S_StartSound,
    S_StopSound,
    S_SoundIsPlaying,
    S_CacheSounds,
};

/* ---------- music: nothing ---------- */

static boolean M_Init(void) { return true; }
static void M_Shutdown(void) {}
static void M_SetVolume(int volume) { (void)volume; }
static void M_Pause(void) {}
static void M_Resume(void) {}
static void *M_Register(void *data, int len) { (void)len; return data; }
static void M_Unregister(void *handle) { (void)handle; }
static void M_Play(void *handle, boolean looping) { (void)handle; (void)looping; }
static void M_Stop(void) {}
static boolean M_IsPlaying(void) { return false; }
static void M_Poll(void) {}

music_module_t DG_music_module = {
    sound_devices,
    0,
    M_Init,
    M_Shutdown,
    M_SetVolume,
    M_Pause,
    M_Resume,
    M_Register,
    M_Unregister,
    M_Play,
    M_Stop,
    M_IsPlaying,
    M_Poll,
};
