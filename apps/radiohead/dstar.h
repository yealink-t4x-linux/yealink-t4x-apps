// SPDX-License-Identifier: AGPL-3.0-or-later
/* dstar: D-STAR digital voice over IP, as a reflector carries it: DExtra
 * (XRF and XLX reflectors, UDP 30001) and DCS (DCS and XLX, UDP 30051).
 *
 * A transmission is a header, then voice frames 20 ms apart: each 9 bytes
 * of AMBE (D-STAR's own, 2400 bit/s with FEC to 3600; the vocoder's D-STAR
 * rate) and 3 bytes of slow data. Frames are numbered 0 to 20 and round
 * again; frame 0 carries a sync in its slow data, the others a scrambled
 * stream of which the 20-character text message is the first 24 bytes.
 * The last frame is marked.
 *
 * The header is 41 bytes: three flag bytes, RPT2 (the destination repeater,
 * for a reflector its callsign and module), RPT1 (where it departs: our
 * callsign and our module), UR (who it is for: CQCQCQ), MY and MY's
 * four-character suffix, then a CRC. DCS repeats the header in every voice
 * packet, without the CRC, and the text message too.
 *
 * The layouts follow xlxd and ircDDBGateway (GPL); tests/test_dstar.c
 * checks this file against them. */
#ifndef RADIO_DSTAR_H
#define RADIO_DSTAR_H
#include <netinet/in.h>
#include <stdint.h>
#include "net.h"

#define DS_AMBE 9                 /* a 72-bit D-STAR AMBE frame */
#define DS_SLOW 3                 /* slow data in each frame */
#define DS_SUPER 21               /* frames to a superframe: 420 ms */
#define DS_HEADER 41
#define DS_TEXT 20                /* the slow data's text message */
#define DS_DEXTRA_PORT 30001
#define DS_DCS_PORT 30051

struct ds_header {
    uint8_t flag[3];
    char rpt2[9], rpt1[9], ur[9], my[9], sfx[5];   /* space-padded, as sent */
};

/* the CRC of a header's first 39 bytes (CRC-CCITT as D-STAR has it: X.25) */
uint16_t ds_crc(const uint8_t *p, int n);
/* a header as its 41 bytes, CRC added; and back: 0, or -1 if the CRC is wrong (check: 0 skips it) */
void ds_header_pack(const struct ds_header *h, uint8_t out[DS_HEADER]);
int ds_header_unpack(const uint8_t in[DS_HEADER], struct ds_header *h, int check);
/* a field set from text: upper case, space-padded to n (8 or 4), with the module in the last place if given */
void ds_field(char *dst, int n, const char *text, char module);
/* a field as text: trailing spaces gone */
void ds_trim(char *dst, const char *field, int n);

/* AMBE silence, and the pattern that ends a transmission */
extern const uint8_t ds_ambe_silence[DS_AMBE];
extern const uint8_t ds_end_ambe[DS_AMBE];

/* The slow data of frame seq (0 to 20) with this text message (up to 20
 * characters; NULL or "" for none): the sync in frame 0, the message in 1 to
 * 8, filler after, each scrambled. */
void ds_slow_put(int seq, const char *text, uint8_t out[DS_SLOW]);
/* A message being read from the slow data frame by frame. */
struct ds_slow_rx {
    uint8_t half[3];              /* the first half of a six-byte block */
    int have_half;
    char text[DS_TEXT + 1];
    int parts;                    /* bit n: block n (five characters) received */
};
void ds_slow_reset(struct ds_slow_rx *r);
/* 1 when the message has just become whole */
int ds_slow_add(struct ds_slow_rx *r, int seq, const uint8_t in[DS_SLOW]);

/* ---------- the network: a DExtra or DCS reflector ---------- */

enum ds_proto { DS_DEXTRA, DS_DCS };

/* what a reflector sent: a header, or a voice frame of a stream */
struct ds_frame {
    uint16_t stream;
    int is_header;                /* DExtra's header packet; DCS's each packet has one */
    int voice;                    /* a voice frame: DExtra's voice packets, every DCS packet */
    struct ds_header header;
    int seq, last;
    uint8_t ambe[DS_AMBE], slow[DS_SLOW];
    char text[DS_TEXT + 1];       /* DCS: the message in the packet, or "" */
};

/* packets, for tests: each returns its length */
int ds_dextra_link(uint8_t out[11], const char *callsign, char module, char refl_module);   /* refl_module ' ': unlink */
int ds_dextra_poll(uint8_t out[9], const char *callsign);
int ds_dextra_header(uint8_t out[56], uint16_t stream, const struct ds_header *h);
int ds_dextra_voice(uint8_t out[27], uint16_t stream, int seq, int last, const uint8_t ambe[DS_AMBE], const uint8_t slow[DS_SLOW]);
int ds_dcs_link(uint8_t out[519], const char *callsign, char module, char refl_module, const char *reflector);
int ds_dcs_unlink(uint8_t out[19], const char *callsign, char module, const char *reflector);
int ds_dcs_poll(uint8_t out[17], const char *callsign, char module, const char *reflector, char refl_module);
int ds_dcs_voice(uint8_t out[100], uint16_t stream, const struct ds_header *h, int seq, int last, uint32_t count,
                 const uint8_t ambe[DS_AMBE], const uint8_t slow[DS_SLOW], const char *text);
/* a reflector's packet: 1 a frame (f filled), 0 something else, -1 not one */
int ds_parse(enum ds_proto p, const uint8_t *in, int n, struct ds_frame *f);
/* an answer to a link: 1 ACK, -1 NAK, 0 neither */
int ds_link_answer(const uint8_t *in, int n);

struct dsnet_cfg {
    char host[64];
    int port;
    enum ds_proto proto;
    char callsign[16];            /* the station's: MY, and with our module RPT1 */
    char module;                  /* ours, as a repeater's: D */
    char reflector[16];           /* the reflector's callsign, as XLX123, XRF123 or DCS001 */
    char refl_module;             /* A to Z */
    char text[DS_TEXT + 1];       /* DCS: the message sent in every packet */
};

typedef void (*dsnet_frame_fn)(void *ctx, const struct ds_frame *f);

struct dsnet {
    struct dsnet_cfg cfg;
    int fd;
    int step;
    enum net_link link;
    struct sockaddr_in addr;
    long long deadline, last_rx, next_poll, retry_at;
    int retry_ms;
    uint32_t dcs_count;           /* DCS: frames sent, in every packet */
    struct ds_header tx_header;   /* DCS: the header of the stream being sent, in every packet */
    unsigned long rx_packets, tx_packets;
    net_link_fn on_link;
    dsnet_frame_fn on_frame;
    void *ctx;
};

void dsnet_init(struct dsnet *n);
/* Link to a reflector module. A callsign that does not fit is refused at once. */
void dsnet_start(struct dsnet *n, const struct dsnet_cfg *cfg, long long now_us);
void dsnet_stop(struct dsnet *n);         /* unlinks if linked */
int dsnet_fd(const struct dsnet *n);
void dsnet_read(struct dsnet *n, long long now_us);
void dsnet_tick(struct dsnet *n, long long now_us);
/* The header of a stream (DExtra: sent twice, as a lost one loses the
 * transmission; DCS: kept for the voice packets), then its voice frames.
 * 0, or -1 if the link is not up. */
int dsnet_send_header(struct dsnet *n, uint16_t stream, const struct ds_header *h);
int dsnet_send_voice(struct dsnet *n, uint16_t stream, int seq, int last, const uint8_t ambe[DS_AMBE], const uint8_t slow[DS_SLOW]);
/* the header we send for a stream: RPT1 us and our module, RPT2 the reflector and its module */
void dsnet_tx_header(const struct dsnet *n, const char *ur, const char *suffix, struct ds_header *h);
#endif
