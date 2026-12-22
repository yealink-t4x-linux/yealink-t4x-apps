// SPDX-License-Identifier: AGPL-3.0-or-later
/* ysf: Yaesu System Fusion (C4FM) over IP, as a YSF reflector carries it, and
 * the voice of its V/D mode 2 ("DN"), which is the AMBE+2 of DMR without
 * DMR's FEC: so the vocoder's DMR rate (ambe.h, rate 33) serves YSF too, and
 * each 72-bit DMR frame is repacked to and from YSF's 104-bit voice channel.
 *
 * A YSF frame is 120 bytes, 100 ms: a 40-bit sync, the FICH (frame
 * information: 48 bits, Golay(24,12), a CRC, rate 1/2 convolutional code,
 * interleaved to 200), then five 144-bit blocks. In a header or terminator
 * each block is 72 bits of CSD1 and 72 of CSD2 (callsigns); in a V/D mode 2
 * communications frame, 40 bits of DCH (ten bytes of text, one kind per
 * frame number) and 104 of VCH (one 20 ms voice frame).
 *
 * The constants and layouts follow MMDVMHost and MMDVM_CM (G4KLX and others,
 * GPL-2.0-or-later); tests/oracle checks this file against them. */
#ifndef RADIO_YSF_H
#define RADIO_YSF_H
#include <netinet/in.h>
#include <stdint.h>
#include "net.h"

#define YSF_FRAME 120             /* bytes: 100 ms */
#define YSF_NET_LEN 155           /* a YSFD packet: 35 bytes of header, then a frame */
#define YSF_CALL 10               /* a callsign field, space-padded */
#define YSF_VOICE 5               /* 20 ms voice frames in a frame */
#define YSF_AMBE 9                /* a 72-bit DMR-format AMBE+2 frame */

/* frame information: what kind of frame */
enum { YSF_FI_HEADER = 0, YSF_FI_COMM = 1, YSF_FI_TERM = 2, YSF_FI_TEST = 3 };
/* data type */
enum { YSF_DT_VD1 = 0, YSF_DT_DATA_FR = 1, YSF_DT_VD2 = 2, YSF_DT_VW = 3 };

struct ysf_fich {
    int fi;                       /* YSF_FI_* */
    int cs;                       /* callsign information: 2 */
    int cm;                       /* call mode: 0 group (CQ), 3 individual */
    int bn, bt;                   /* block number and total */
    int fn, ft;                   /* frame number and total */
    int dev;                      /* the radio's deviation: 0 */
    int mr;                       /* message route: 0 direct */
    int voip;                     /* sent over the internet */
    int dt;                       /* YSF_DT_* */
    int sql;                      /* squelch: 0 */
    int sq;                       /* squelch code, which newer radios use as DG-ID: 0 to 127 */
};

/* the FICH, and the sync before it */
void ysf_fich_put(uint8_t frame[YSF_FRAME], const struct ysf_fich *f);
int ysf_fich_get(const uint8_t frame[YSF_FRAME], struct ysf_fich *f);       /* 0, or -1 if damaged */
void ysf_sync_put(uint8_t frame[YSF_FRAME]);

/* A header's or terminator's callsigns: CSD1 is the destination and source
 * (ten bytes each), CSD2 the downlink and uplink. Returns bit 1 if CSD1 was
 * good, bit 2 if CSD2 was; what was not is left as it was. */
void ysf_csd_put(uint8_t frame[YSF_FRAME], const uint8_t csd1[20], const uint8_t csd2[20]);
int ysf_csd_get(const uint8_t frame[YSF_FRAME], uint8_t csd1[20], uint8_t csd2[20]);

/* V/D mode 2: the DCH, ten bytes (frame number 0 the destination, 1 the
 * source, 2 downlink, 3 uplink, then remarks) */
void ysf_dch_put(uint8_t frame[YSF_FRAME], const uint8_t dch[YSF_CALL]);
int ysf_dch_get(const uint8_t frame[YSF_FRAME], uint8_t dch[YSF_CALL]);       /* 0, or -1 if damaged */

/* V/D mode 2: voice frame n (0 to 4), from and to the vocoder's 72-bit DMR
 * frame. Getting it returns how many of its 27 bit triplets were mended. */
void ysf_vch_put(uint8_t frame[YSF_FRAME], int n, const uint8_t ambe[YSF_AMBE]);
int ysf_vch_get(const uint8_t frame[YSF_FRAME], int n, uint8_t ambe[YSF_AMBE]);

/* the parts, for tests */
uint32_t ysf_golay23_encode(uint32_t data12);
uint32_t ysf_golay24_encode(uint32_t data12);
int ysf_golay23_decode(uint32_t code23, uint32_t *data12);   /* errors mended, 0 to 3 */
int ysf_golay24_decode(uint32_t code24, uint32_t *data12);   /* errors mended, or -1 */
uint32_t ysf_prng(uint32_t a12);                             /* the 23-bit mask on AMBE+2's second word */
uint16_t ysf_crc(const uint8_t *p, int n);                    /* CRC-CCITT, as stored after p */
void ysf_conv_encode(const uint8_t *in, uint8_t *out, int nbits);
void ysf_viterbi(const uint8_t *in, int npairs, uint8_t *out, int nbits);
/* AMBE+2's 49 bits, as three words of 12, 12 and 25, from and to DMR's 72 */
void ysf_ambe_words(const uint8_t ambe[YSF_AMBE], uint32_t *a, uint32_t *b, uint32_t *c);
void ysf_ambe_frame(uint32_t a, uint32_t b, uint32_t c, uint8_t ambe[YSF_AMBE]);

/* ---------- the network: a YSF reflector ---------- */

/* a YSFD packet: the gateway (us, or the station's), source, destination, a
 * count that goes up a frame at a time, and whether it is the last */
struct ysf_packet {
    char gateway[YSF_CALL + 1], src[YSF_CALL + 1], dst[YSF_CALL + 1];   /* trailing spaces gone */
    int count, end;
    uint8_t frame[YSF_FRAME];
};
int ysf_packet_pack(const struct ysf_packet *p, uint8_t out[YSF_NET_LEN]);
int ysf_packet_unpack(const uint8_t *in, int n, struct ysf_packet *p);   /* 0, or -1 */
/* a poll (YSFP) or unlink (YSFU): 14 bytes */
int ysf_ctl_pack(const char *magic, const char *callsign, uint8_t out[14]);

struct ysfnet_cfg {
    char host[64];
    int port;                     /* 42000 */
    char callsign[16];
};

typedef void (*ysfnet_packet_fn)(void *ctx, const struct ysf_packet *p);

struct ysfnet {
    struct ysfnet_cfg cfg;
    int fd;
    int step;
    enum net_link link;
    struct sockaddr_in addr;
    char name[32];                /* what the reflector calls itself in its answer to a poll */
    long long deadline, last_rx, next_poll, retry_at;
    int retry_ms;
    unsigned long rx_packets, tx_packets;
    net_link_fn on_link;
    ysfnet_packet_fn on_packet;
    void *ctx;
};

void ysfnet_init(struct ysfnet *n);
/* Link to a reflector: polls until it answers, then every 5 s. A callsign
 * that does not fit is refused at once (link down, "login_refused"). */
void ysfnet_start(struct ysfnet *n, const struct ysfnet_cfg *cfg, long long now_us);
void ysfnet_stop(struct ysfnet *n);       /* YSFU if linked */
int ysfnet_fd(const struct ysfnet *n);
void ysfnet_read(struct ysfnet *n, long long now_us);
void ysfnet_tick(struct ysfnet *n, long long now_us);
/* 0, or -1 if the link is not up */
int ysfnet_send(struct ysfnet *n, const struct ysf_packet *p);
#endif
