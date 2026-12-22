// SPDX-License-Identifier: AGPL-3.0-or-later
/* vmod: codec modules, vocoders in a program of their own (MODULES.md).
 * RadioHead finds them among its installed modules (T48_MODULES), reading each
 * one's manifest for the codecs it offers, and starts one when a mode needs
 * its codec. Non-blocking, as ambe.h is: feed it what its socket says with
 * vmod_read(), call vmod_tick() now and then, and results come back through
 * callbacks, in the order they were asked for. Two channels: one to encode
 * and one to decode. */
#ifndef RADIO_VMOD_H
#define RADIO_VMOD_H
#include <stdint.h>
#include <sys/types.h>

#define VMOD_PROTOCOL 1
#define VMOD_MAX 8                /* modules looked at */
#define VMOD_CODECS 8             /* codecs a module may offer */
#define VMOD_ENC 0                /* the channels RadioHead opens */
#define VMOD_DEC 1
#define VMOD_SAMPLES 160          /* 20 ms at 8000 a second, for every codec so far */
#define VMOD_FRAME_MAX 64         /* the most bytes a frame may be */
#define VMOD_INFLIGHT 8           /* requests outstanding on a channel */

/* frame kinds: the first byte of a binary message */
#define VMOD_K_ENCODE 0x01
#define VMOD_K_DECODE 0x02
#define VMOD_K_ENCODED 0x81
#define VMOD_K_DECODED 0x82

/* the time limits, in ms */
#define VMOD_REGISTER_MS 3000
#define VMOD_ACK_MS 1000
#define VMOD_FRAME_MS 1000         /* a frame unanswered this long: the module has hung */

/* an installed codec module, from its manifest */
struct vmod_info {
    char id[48], name[48], version[24];
    char dir[256], exec[256];
    char codecs[VMOD_CODECS][24];
    int ncodecs;
    char settings[1024];          /* its settings as a JSON object, by key: the manifest's defaults, or the owner's,
                                   * which the phone hands RadioHead as "<id>:<key>" (firmware level 13); "" with none */
};

/* the codecs RadioHead knows: name, bytes a frame, and the mode it serves */
struct vmod_codec { const char *name; int bytes; };
const struct vmod_codec *vmod_codec_find(const char *name);

/* the installed codec modules, from a T48_MODULES value: how many */
int vmod_scan(const char *modules, struct vmod_info *out, int max);
/* the first of them offering codec, or NULL */
const struct vmod_info *vmod_find(const struct vmod_info *all, int n, const char *codec);

enum vmod_state { VMOD_CLOSED, VMOD_STARTING, VMOD_OPENING, VMOD_READY, VMOD_FAILED };

typedef void (*vmod_pcm_fn)(void *ctx, int ch, const int16_t *pcm, int n);
typedef void (*vmod_bits_fn)(void *ctx, int ch, const uint8_t *bits, int n);
typedef void (*vmod_state_fn)(void *ctx, enum vmod_state st, const char *why);

struct vmod {
    enum vmod_state state;
    int fd;
    pid_t pid;
    char name[48], version[24], codec[24];
    char settings[1024];           /* sent after the register: the module's vmod_info settings */
    int bytes;                     /* a frame of this codec */
    int enc_ok, dec_ok;            /* what the module said it can do with it */
    int opened;                    /* channels acknowledged */
    long long deadline_us;         /* the register or an ack is due */
    uint16_t seq[2];               /* the next request on each channel */
    int inflight[2];
    long long sent_at[2][VMOD_INFLIGHT];   /* when each outstanding request went, oldest first */
    int want_silence, silence_ok;  /* an encoding of silence, asked for once the encoder is open */
    uint8_t silence[VMOD_FRAME_MAX];
    unsigned long frames_in, frames_out;
    long long slowest_us;          /* the longest a frame has waited for its answer, since vmod_slowest() */
    vmod_pcm_fn on_pcm;
    vmod_bits_fn on_bits;
    vmod_state_fn on_state;
    void *ctx;
};

void vmod_init(struct vmod *v);
/* Start the module's program and open both channels for codec. 0, or -1 (and on_state FAILED). */
int vmod_start(struct vmod *v, const struct vmod_info *m, const char *codec, long long now_us);
/* the socket is readable: -1 when the module has gone (on_state FAILED) */
int vmod_read(struct vmod *v, long long now_us);
/* time limits; call at least every 100 ms */
void vmod_tick(struct vmod *v, long long now_us);
/* 0, or -1 if not ready, the channel is full or the module has gone */
int vmod_encode(struct vmod *v, const int16_t *pcm, long long now_us);   /* VMOD_SAMPLES */
int vmod_decode(struct vmod *v, const uint8_t *bits, long long now_us);  /* v->bytes */
/* a fresh decoder, between calls */
int vmod_reset(struct vmod *v);
/* stop the program and close the socket: no callback */
void vmod_stop(struct vmod *v);
const char *vmod_state_name(enum vmod_state st);
/* the longest wait for an answer since the last call, in ms; and start again */
int vmod_slowest(struct vmod *v);
#endif
