// SPDX-License-Identifier: AGPL-3.0-or-later
/* homebrew: the network protocol between a DMR hotspot (MMDVMHost) and a DMR
 * master, over UDP. Shared by the network client (net.c) and the test master
 * (tools/dmrmaster.c).
 *
 *   client                         master
 *   RPTL id                  ->
 *                            <-    RPTACK salt(4)          (or MSTNAK id)
 *   RPTK id sha256(salt+pw)  ->
 *                            <-    RPTACK id
 *   RPTC id config(294)      ->
 *                            <-    RPTACK id               linked
 *   RPTPING id               ->    every 5 s
 *                            <-    MSTPONG id
 *   DMRD ...                 <->   voice and data, 55 bytes
 *   RPTCL id                 ->    leaving                 (MSTCL id: the master is)
 *
 * Ids are 32-bit big-endian. A DMRD packet is "DMRD", a sequence byte, the
 * source and destination (24 bits each), the repeater's id, a flags byte, a
 * stream id (32 bits), the 33-byte burst, then BER and RSSI. */
#ifndef RADIO_HOMEBREW_H
#define RADIO_HOMEBREW_H
#include <stdint.h>
#include <string.h>

#define HB_DMRD_LEN 55
#define HB_CONFIG_LEN 302          /* RPTC with its id */
#define HB_PORT 62031

/* the flags byte */
#define HB_SLOT2 0x80              /* timeslot 2; clear for 1 */
#define HB_PRIVATE 0x40            /* a private (unit to unit) call; clear for group */
#define HB_FT_VOICE 0x00           /* frame type, bits 5-4 */
#define HB_FT_VOICE_SYNC 0x10
#define HB_FT_DATA_SYNC 0x20
#define HB_FT_MASK 0x30
#define HB_DT_MASK 0x0F            /* data type, or the voice burst's place A=0 to F=5 */

struct hb_dmrd {
    uint8_t seq;
    uint32_t src, dst, repeater;
    int slot;                      /* 1 or 2 */
    int priv;                      /* 1: private call */
    int ftype;                     /* HB_FT_* */
    int dtype;                     /* data type, or voice place */
    uint32_t stream;
    uint8_t burst[33];
    uint8_t ber, rssi;
};

static inline void hb_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline void hb_put24(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 16); p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)v; }
static inline uint32_t hb_get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline uint32_t hb_get24(const uint8_t *p) { return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]; }

static inline int hb_is(const uint8_t *p, int n, const char *tag)
{
    size_t l = strlen(tag);
    return n >= (int)l && !memcmp(p, tag, l);
}

static inline void hb_dmrd_pack(const struct hb_dmrd *d, uint8_t out[HB_DMRD_LEN])
{
    memcpy(out, "DMRD", 4);
    out[4] = d->seq;
    hb_put24(out + 5, d->src);
    hb_put24(out + 8, d->dst);
    hb_put32(out + 11, d->repeater);
    out[15] = (uint8_t)((d->slot == 2 ? HB_SLOT2 : 0) | (d->priv ? HB_PRIVATE : 0) | (d->ftype & HB_FT_MASK) | (d->dtype & HB_DT_MASK));
    hb_put32(out + 16, d->stream);
    memcpy(out + 20, d->burst, 33);
    out[53] = d->ber;
    out[54] = d->rssi;
}

/* 0, or -1 if it is not a DMRD packet */
static inline int hb_dmrd_unpack(const uint8_t *p, int n, struct hb_dmrd *d)
{
    if (n < 53 || memcmp(p, "DMRD", 4)) return -1;
    d->seq = p[4];
    d->src = hb_get24(p + 5);
    d->dst = hb_get24(p + 8);
    d->repeater = hb_get32(p + 11);
    d->slot = (p[15] & HB_SLOT2) ? 2 : 1;
    d->priv = (p[15] & HB_PRIVATE) ? 1 : 0;
    d->ftype = p[15] & HB_FT_MASK;
    d->dtype = p[15] & HB_DT_MASK;
    d->stream = hb_get32(p + 16);
    memcpy(d->burst, p + 20, 33);
    d->ber = n > 53 ? p[53] : 0;
    d->rssi = n > 54 ? p[54] : 0;
    return 0;
}
#endif
