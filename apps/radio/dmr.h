// SPDX-License-Identifier: AGPL-3.0-or-later
/* dmr: the parts of a DMR burst (ETSI TS 102 361-1) that a network client
 * needs to make and read voice calls. A burst is 33 bytes, 264 bits, the
 * first bit the top bit of byte 0:
 *
 *   bits 0-107     voice: AMBE frame 1 and the first half of frame 2
 *                  data: 98 bits of information, then 10 bits of slot type
 *   bits 108-155   sync, or (voice B to F) EMB 8 + embedded signalling 32 + EMB 8
 *   bits 156-263   voice: the second half of frame 2, then frame 3
 *                  data: 10 bits of slot type, then 98 bits of information */
#ifndef RADIO_DMR_H
#define RADIO_DMR_H
#include <stdint.h>

#define DMR_BURST 33
#define DMR_AMBE 9              /* one 72-bit AMBE+2 frame */

/* data types in the slot type */
#define DMR_DT_VOICE_HEADER 1
#define DMR_DT_TERMINATOR 2

/* full link control opcodes */
#define DMR_FLCO_GROUP 0
#define DMR_FLCO_PRIVATE 3

/* the 48-bit syncs */
#define DMR_SYNC_BS_VOICE 0x755FD7DF75F7ULL
#define DMR_SYNC_BS_DATA 0xDFF57D75DF5DULL
#define DMR_SYNC_MS_VOICE 0x7F7D5DD57DFDULL
#define DMR_SYNC_MS_DATA 0xD5D7F77FD757ULL

/* link control status of an embedded fragment */
#define DMR_LCSS_SINGLE 0
#define DMR_LCSS_FIRST 1
#define DMR_LCSS_LAST 2
#define DMR_LCSS_CONT 3

struct dmr_lc {
    int flco;            /* DMR_FLCO_* */
    int fid;             /* feature set: 0, the standard one */
    int options;         /* service options */
    uint32_t dst, src;   /* 24 bits each */
};

/* bits of a byte array, the first the top bit of byte 0 */
static inline int dmr_bit(const uint8_t *b, int i) { return (b[i >> 3] >> (7 - (i & 7))) & 1; }
static inline void dmr_set(uint8_t *b, int i, int v)
{
    if (v) b[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
    else b[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
}

/* link control as its 9 bytes, and back */
void dmr_lc_pack(const struct dmr_lc *lc, uint8_t out[9]);
void dmr_lc_unpack(const uint8_t in[9], struct dmr_lc *lc);

/* BPTC(196,96): 96 bits to 196 interleaved, and back. Decoding corrects what
 * Hamming can; returns -1 if it could not. */
void dmr_bptc_encode(const uint8_t in96[12], uint8_t out196[25]);
int dmr_bptc_decode(const uint8_t in196[25], uint8_t out96[12]);

/* RS(12,9) parity of 9 bytes, as the three bytes that follow them */
void dmr_rs129(const uint8_t in[9], uint8_t parity[3]);

/* a burst's parts */
void dmr_put_sync(uint8_t *burst, uint64_t sync);
uint64_t dmr_get_sync(const uint8_t *burst);
void dmr_put_slot_type(uint8_t *burst, int cc, int dtype);
int dmr_get_slot_type(const uint8_t *burst, int *cc, int *dtype);   /* 0, or -1 if damaged */
void dmr_put_emb(uint8_t *burst, int cc, int pi, int lcss);
int dmr_get_emb(const uint8_t *burst, int *cc, int *pi, int *lcss); /* 0, or -1 if damaged */
void dmr_put_info(uint8_t *burst, const uint8_t raw196[25]);
void dmr_get_info(const uint8_t *burst, uint8_t raw196[25]);

/* A whole voice header or terminator: full LC, slot type and BS data sync. */
void dmr_make_lc_burst(uint8_t *burst, const struct dmr_lc *lc, int dtype, int cc);
/* The LC from a header or terminator: 0, or -1 if it is damaged. */
int dmr_read_lc_burst(const uint8_t *burst, int dtype, struct dmr_lc *lc);

/* Embedded LC: the four 32-bit fragments carried by voice bursts B to E. */
void dmr_embedded_lc(const struct dmr_lc *lc, uint8_t frag[4][4]);
void dmr_put_embedded(uint8_t *burst, const uint8_t frag[4]);
/* Collect fragments as they come; returns 1 when B to E made a good LC. */
struct dmr_emb_rx { uint8_t raw[16]; int have; };
int dmr_embedded_add(struct dmr_emb_rx *rx, const uint8_t *burst, int lcss, struct dmr_lc *lc);

/* The three AMBE frames of a voice burst. */
void dmr_get_ambe(const uint8_t *burst, uint8_t ambe[3][DMR_AMBE]);
void dmr_put_ambe(uint8_t *burst, const uint8_t ambe[3][DMR_AMBE]);

/* A whole voice burst: n is 0 (A, voice sync) to 5 (F); frag is the embedded
 * LC; cc the colour code. */
void dmr_make_voice(uint8_t *burst, int n, const uint8_t ambe[3][DMR_AMBE], const uint8_t frag[4][4], int cc);

/* AMBE+2 silence, for gaps */
extern const uint8_t dmr_ambe_silence[DMR_AMBE];
#endif
