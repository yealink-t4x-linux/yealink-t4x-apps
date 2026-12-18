// SPDX-License-Identifier: AGPL-3.0-or-later
/* m17: the M17 reflector client device (module "m17-net"), and what an M17
 * stream is made of on the network.
 *
 * From the M17 Protocol Specification (https://spec.m17project.org/):
 *   - Part I, Air Interface, v2.1.1: the Link Setup Data (DST, SRC, TYPE,
 *     META: 28 bytes), the CRC (polynomial 0x5935, start 0xFFFF, nothing
 *     reflected), the TYPE bits, Stream Contents (frame number with the last
 *     frame in its top bit, then 128 bits: two Codec2 3200 frames) and
 *     Address Encoding (base 40, nine characters, broadcast 0xFFFFFFFFFFFF).
 *   - Part II, Internet Interface (draft, github.com/M17-Project/M17_inet):
 *     the 54-byte stream packet ("M17 ", stream id, LSD, frame number,
 *     payload, CRC over all before it) and the reflector's control packets:
 *     CONN and its ACKN or NACK, PING from the reflector every 3 s answered
 *     by PONG, DISC either way. UDP, port 17000 by default. Silence for 30 s
 *     means the other end has gone.
 * Non-blocking but for looking up the host name. */
#ifndef RADIO_M17_H
#define RADIO_M17_H
#include <netinet/in.h>
#include <stdint.h>
#include "net.h"                 /* enum net_link: the same link states for every network device */

#define M17_PORT 17000
#define M17_PKT_LEN 54           /* a stream packet */
#define M17_LSD_LEN 28
#define M17_PAYLOAD 16           /* two Codec2 3200 frames */
#define M17_C2_BYTES 8           /* one Codec2 3200 frame: 20 ms */
#define M17_FN_LAST 0x8000
#define M17_CALL_MAX 9           /* characters in an address */

/* TYPE (Part I, LSF TYPE): stream, voice (Codec2 3200), no encryption, the
 * CAN in bits 7 to 10 */
#define M17_TYPE_STREAM 0x0001
#define M17_TYPE_VOICE (2 << 1)
#define M17_TYPE_DATA_MASK (3 << 1)
#define M17_TYPE_ENC_MASK (3 << 3)
#define M17_TYPE_CAN(t) (((t) >> 7) & 15)
#define M17_TYPE(can) (M17_TYPE_STREAM | M17_TYPE_VOICE | (((can) & 15) << 7))

/* ---------- addresses and packets ---------- */

/* The CRC of n bytes. Over a whole packet with its CRC: 0. */
uint16_t m17_crc(const uint8_t *p, int n);
/* A callsign (up to nine of A-Z 0-9 - / . and spaces; lower case is taken as
 * upper) to its 6-byte address. "ALL" and "@ALL" are BROADCAST. A '#' first,
 * as in "#PARROT", is the extended range: '#' and up to eight more. 0, or -1
 * if it is empty, too long or has a character M17 does not have. */
int m17_addr_encode(const char *call, uint8_t addr[6]);
/* An address as text: the callsign ('#' first for the extended range),
 * trailing spaces kept off, "ALL" for BROADCAST, or "?" and hex for a
 * reserved one. out: 16 bytes. */
void m17_addr_decode(const uint8_t addr[6], char *out);
int m17_addr_is_broadcast(const uint8_t addr[6]);

struct m17_stream {
    uint16_t sid;                /* the stream id: random, one per transmission */
    uint8_t dst[6], src[6];
    uint16_t type;
    uint8_t meta[14];
    uint16_t fn;                 /* with M17_FN_LAST on the last frame */
    uint8_t payload[M17_PAYLOAD];
};

void m17_stream_pack(const struct m17_stream *s, uint8_t out[M17_PKT_LEN]);
/* 0, or -1 if it is not a stream packet or its CRC is wrong */
int m17_stream_unpack(const uint8_t *p, int len, struct m17_stream *s);
int m17_is(const uint8_t *p, int len, const char *magic);   /* the first four bytes */

/* ---------- the reflector client ---------- */

struct m17net_cfg {
    char host[64];
    int port;
    char callsign[16];           /* the station's */
    char module;                 /* A to Z */
};

typedef void (*m17net_stream_fn)(void *ctx, const struct m17_stream *s);

struct m17net {
    struct m17net_cfg cfg;
    uint8_t me[6];               /* the station's address */
    int fd;
    int step;
    enum net_link link;
    struct sockaddr_in addr;
    long long deadline, last_rx, next_pong, retry_at;
    int retry_ms;
    unsigned long rx_packets, tx_packets;
    net_link_fn on_link;
    m17net_stream_fn on_stream;
    void *ctx;
};

void m17net_init(struct m17net *n);
/* Connect to a reflector module. A callsign M17 cannot carry is refused at
 * once (link down, "bad_callsign"). */
void m17net_start(struct m17net *n, const struct m17net_cfg *cfg, long long now_us);
void m17net_stop(struct m17net *n);    /* DISC if linked */
int m17net_fd(const struct m17net *n);
void m17net_read(struct m17net *n, long long now_us);
void m17net_tick(struct m17net *n, long long now_us);
/* Send a stream packet. 0, or -1 if the link is not up. */
int m17net_send(struct m17net *n, const struct m17_stream *s);
#endif
