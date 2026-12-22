// SPDX-License-Identifier: AGPL-3.0-or-later
/* audio: between the vocoder's 8000 samples a second and the phone's 16000.
 * Half-band filters both ways (fixed point), a playout buffer for received
 * speech, and the microphone for transmitting. Used by the service thread
 * only: the sound and microphone rings are shared memory, so this thread may
 * use them; switching the microphone on and off is for the app's main thread. */
#ifndef RADIO_AUDIO_H
#define RADIO_AUDIO_H
#include <stdint.h>

#define HB_TAPS 8                /* odd taps each side */

struct up2 { int16_t h[2 * HB_TAPS]; };
struct down2 { int16_t h[4 * HB_TAPS]; int phase; };

void up2_init(struct up2 *u);
void up2(struct up2 *u, const int16_t *in, int n, int16_t *out);          /* out: 2n */
void down2_init(struct down2 *d);
int down2(struct down2 *d, const int16_t *in, int n, int16_t *out);       /* how many out */

/* received speech, at 8 kHz, to the sound ring */
void play_open(void);
void play_push(const int16_t *pcm8k, int n);
void play_tick(void);               /* every 10 ms or so */
void play_flush(void);              /* throw away what has not been played */
int play_active(void);              /* something is queued or playing */
unsigned play_holes(void);          /* times the sound ran out and more came after: a hole heard, since the start */
void play_hole_reset(void);         /* what ran out before this is not a hole: a new call */
void play_hole_report(char *out, int n, unsigned *sound_dry);   /* where this call's holes were; the phone's dry count */
int play_stretch(void);             /* this call's sound stretched (+) or squeezed (-), in tenths of a percent */
int play_rate(void);                /* samples a second the phone took in this call (16000 if its clock is true), 0: too short */
void play_prime(int ms);            /* sound held back before playing starts (120 ms until set); each hole adds 60 */
void play_volume(int v);            /* 0 to 15, the app's own volume; main thread only */

/* the microphone (or a test tone), at 8 kHz, 160 samples at a time */
void cap_start(int tone);
void cap_stop(void);
void cap_tick(void);                /* read what the microphone has */
void cap_frame(int16_t out[160]);   /* the next 20 ms; silence when there is nothing */
int cap_level(void);                /* the loudest of the last frame, 0 to 100 */
int cap_peak(void);                 /* the same as a sample, 0 to 32767 */
#endif
