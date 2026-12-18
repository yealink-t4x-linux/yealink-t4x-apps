// SPDX-License-Identifier: AGPL-3.0-or-later
/* echolink: EchoLink's packets, and the client device ("echolink-net") that
 * logs in to an addressing server and holds a QSO with one node.
 *
 * EchoLink is not published as a standard. What is here follows the notes in
 * KC1FSZ's MicroLink (docs/el_supplement.md) and what svxlink's echolib sends,
 * which works with the real network:
 *   - an addressing server over TCP port 5200, one request per connection, the
 *     answer ended by the server closing: "l" to log in (and say ONLINE, BUSY
 *     or OFF), "V" to look up one station's address;
 *   - a QSO between two stations over UDP: RTCP on 5199 (an SDES packet that
 *     says who we are, sent every 10 s as a keep-alive, and BYE), RTP on 5198
 *     (GSM 06.10 audio, four 20 ms frames to a packet, and "oNDATA" text).
 * The node's address comes from the addressing server; the node in turn asks
 * the server whether we are logged in, from the address our packets came from.
 *
 * Non-blocking but for looking up a host name. */
#ifndef RADIO_ECHOLINK_H
#define RADIO_ECHOLINK_H
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include "net.h"

#define EL_PORT 5198              /* RTP; RTCP is the next port */
#define EL_DIR_PORT 5200          /* the addressing server */
#define EL_FRAMES 4               /* GSM frames in an audio packet: 80 ms */
#define EL_GSM_BYTES 33           /* one GSM 06.10 frame, 20 ms, as RFC 3551 packs it */
#define EL_SAMPLES 160            /* 8 kHz samples in a frame */
#define EL_AUDIO_LEN (12 + EL_FRAMES * EL_GSM_BYTES)
#define EL_CALL_MAX 15            /* characters in a callsign, as "*ECHOTEST*" or "N0CALL-L" */
#define EL_TEXT_MAX 512

/* 1 if c can be an EchoLink callsign: 1 to 15 of A-Z, 0-9, *, -, / and . */
int el_callsign_ok(const char *c);

/* ---------- packets ---------- */

/* An audio packet: the RTP header and four GSM frames. EL_AUDIO_LEN bytes. */
int el_audio_pack(uint8_t *out, uint16_t seq, uint32_t ssrc, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES]);
/* 0 with the frames, or -1 if it is not an audio packet */
int el_audio_unpack(const uint8_t *p, int len, uint16_t *seq, uint32_t *ssrc, uint8_t gsm[EL_FRAMES][EL_GSM_BYTES]);

/* RTCP SDES: who we are. cap at least 160. The length, or -1 if it does not fit. */
int el_sdes_pack(uint8_t *out, int cap, const char *callsign, const char *name, uint32_t ssrc, const char *version);
/* RTCP SDES asking the addressing server to tell node_ip that we want a QSO, for a
 * node behind a router (K1RFD's OPEN). */
int el_open_pack(uint8_t *out, int cap, const char *callsign, const char *node_ip);
/* RTCP BYE: the QSO is over. 28 bytes. */
int el_bye_pack(uint8_t *out, uint32_t ssrc);

enum el_rtcp { EL_RTCP_BAD = -1, EL_RTCP_OTHER, EL_RTCP_SDES, EL_RTCP_BYE };
struct el_peer {
    char callsign[EL_CALL_MAX + 1];
    char name[48];
    char note[8];                 /* SDES item 5: PING, OPEN or empty */
};
/* an RTCP packet: SDES with who sent it, BYE, or another one */
enum el_rtcp el_rtcp_parse(const uint8_t *p, int len, struct el_peer *who);

/* "oNDATA" text on the RTP port: station information (each line ended by
 * \r), or a chat line "CALL>text". The length, or -1 if it does not fit. */
int el_info_pack(uint8_t *out, int cap, const char *text, uint32_t ssrc);
enum el_text { EL_TEXT_NONE, EL_TEXT_INFO, EL_TEXT_CHAT };
/* the text of an oNDATA packet, \r as \n, NUL ended; EL_TEXT_NONE if p is not one */
enum el_text el_text_parse(const uint8_t *p, int len, char *out, int n);

/* ---------- the addressing server ---------- */

/* The login, saying our status: "ONLINE", "BUSY" or "OFF". hhmm is the local
 * time as HH:MM. The length, or -1 if it does not fit. */
int el_login_pack(char *out, int cap, const char *callsign, const char *password, const char *status,
                  const char *hhmm, const char *location);
/* The answer to "V": 1 with the node's address (dotted) and number, 0 if it is not
 * logged in ("0"), -1 if the answer is not one. */
int el_lookup_parse(const char *p, int len, char *ip, int ipn, int *node);

/* ---------- the client ---------- */

struct elnet_cfg {
    char host[64];                /* the addressing server */
    int port;                     /* its TCP port: 5200 */
    char callsign[16];            /* the station's, as validated by EchoLink */
    char password[64];
    char name[40];                /* the operator's name, sent with the callsign */
    char location[32];            /* told to the addressing server */
    char node[EL_CALL_MAX + 1];   /* the node to hold a QSO with, by callsign */
    int rtp_port;                 /* ours: 5198, RTCP the next; another for testing */
    int peer_port;                /* the node's: 5198 */
};

typedef void (*elnet_audio_fn)(void *ctx, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES]);
typedef void (*elnet_text_fn)(void *ctx, enum el_text kind, const char *text);

struct elnet {
    struct elnet_cfg cfg;
    int step;
    enum net_link link;
    int rtp, rtcp;                /* UDP, bound to our ports */
    int tcp;                      /* to the addressing server, one request at a time */
    int req;                      /* what the TCP connection is for */
    char tx[512];                 /* the request, and how much of it has gone */
    int txn, txoff;
    char rx[4096];                /* the answer so far */
    int rxn;
    struct sockaddr_in dir;       /* the addressing server */
    struct sockaddr_in peer;      /* the node, RTP port */
    uint32_t ssrc;
    uint16_t seq;
    int tries;
    long long deadline, retry_at, next_keep, next_login, last_rx;
    int retry_ms;
    struct el_peer who;           /* the node, as its SDES says */
    unsigned long rx_packets, tx_packets;
    net_link_fn on_link;
    elnet_audio_fn on_audio;
    elnet_text_fn on_text;
    void *ctx;
};

void elnet_init(struct elnet *n);
/* log in and connect to cfg->node */
void elnet_start(struct elnet *n, const struct elnet_cfg *cfg, long long now_us);
void elnet_stop(struct elnet *n);   /* BYE if in a QSO, and OFF to the addressing server */
/* its sockets, for poll(): up to 3 entries from p; the count */
int elnet_poll(const struct elnet *n, struct pollfd *p);
/* after poll(): the entries elnet_poll() gave */
void elnet_events(struct elnet *n, const struct pollfd *p, int count, long long now_us);
void elnet_tick(struct elnet *n, long long now_us);
/* 1 while a request to the addressing server is open, such as the OFF elnet_stop() sends */
int elnet_busy(const struct elnet *n);
/* Four GSM frames to the node. 0, or -1 if the QSO is not up. */
int elnet_send_audio(struct elnet *n, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES]);
#endif
