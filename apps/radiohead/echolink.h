// SPDX-License-Identifier: AGPL-3.0-or-later
/* echolink: EchoLink's packets, and the client device ("echolink-net") that
 * logs in to an addressing server, holds a QSO with one node, and answers
 * stations that call it.
 *
 * EchoLink is not published as a standard. What is here follows the notes in
 * KC1FSZ's MicroLink (docs/el_supplement.md, with K1RFD's and N1VG's
 * additions, and its packet captures) and what svxlink's echolib sends, which
 * works with the real network:
 *   - an addressing server over TCP port 5200, one request per connection, the
 *     answer ended by the server closing: "-LOGIN" to log in with a challenge
 *     and an MD5 hash, so the password never travels (or "l", the old login,
 *     which sends it as it is), saying ONLINE, BUSY or OFF; "V" to look up one
 *     station's address; "v" to check that a station calling us is logged in
 *     from the address it calls from;
 *   - a QSO between two stations over UDP: RTCP on 5199 (an SDES packet that
 *     says who we are, sent every 10 s as a keep-alive, and BYE), RTP on 5198
 *     (GSM 06.10 audio, four 20 ms frames to a packet, and "oNDATA" text);
 *   - for a station behind a router: PING to the addressing server's RTCP
 *     port keeps a way in open; the server sends OPEN through it when someone
 *     wants a QSO with us, and we answer the caller with OVER and "mcAd" so
 *     its packets get in. Calling a node, we send the server OPEN for it;
 *   - or an EchoLink proxy: one TCP connection to it carries the addressing
 *     server's requests and both UDP ports, so nothing need reach the phone.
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
#define EL_PROXY_PORT 8100        /* an EchoLink proxy */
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
/* RTCP SDES PING to the addressing server, which keeps a way in open for its OPENs */
int el_ping_pack(uint8_t *out, int cap, const char *callsign);
/* RTCP OVER, to a station the addressing server's OPEN named: 20 bytes */
int el_over_pack(uint8_t *out, uint32_t ssrc);
#define EL_MCAD "mcAd"            /* the RTP packet sent with OVER: four bytes */
/* RTCP BYE: the QSO is over. 28 bytes. */
int el_bye_pack(uint8_t *out, uint32_t ssrc);

enum el_rtcp { EL_RTCP_BAD = -1, EL_RTCP_OTHER, EL_RTCP_SDES, EL_RTCP_BYE };
struct el_peer {
    char callsign[EL_CALL_MAX + 1];
    char name[48];
    char note[8];                 /* SDES item 5: PING, OPEN or empty */
    char addr[16];                /* item 3 of an OPEN: the station that wants us */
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

/* The old login, with the password as it is, saying our status: "ONLINE",
 * "BUSY" or "OFF". hhmm is the local time as HH:MM. The length, or -1 if it
 * does not fit. */
int el_login_pack(char *out, int cap, const char *callsign, const char *password, const char *status,
                  const char *hhmm, const char *location);
/* "-LOGIN": the challenge login, the first time with hashed NULL, then again
 * with el_hash_password()'s answer to the challenge. sw_tag names this copy
 * of the app, up to 22 characters. The length, or -1. */
int el_login_ext_pack(char *out, int cap, const char *callsign, const char *status, const char *version,
                      const char *location, const char *hhmm, const char *sw_tag, const char *hashed);
/* MD5 of the password in upper case and the challenge, as 32 lower-case hex digits */
void el_hash_password(const char *password, const char *challenge, char out[33]);
/* The answer to -LOGIN: EL_LOGIN_CHALLENGE with the challenge, EL_LOGIN_OK,
 * EL_LOGIN_REFUSED with the server's reason (bad-password, barred,
 * not-validated, bad-data), or EL_LOGIN_BAD if it is not one. */
enum el_login { EL_LOGIN_BAD = -1, EL_LOGIN_OK, EL_LOGIN_CHALLENGE, EL_LOGIN_REFUSED };
enum el_login el_login_result(const char *p, int len, char *value, int vn);
/* The answer to "V": 1 with the node's address (dotted) and number, 0 if it is not
 * logged in ("0"), -1 if the answer is not one. */
int el_lookup_parse(const char *p, int len, char *ip, int ipn, int *node);
/* "v": is callsign logged in from ip? The server answers "1" or "0". */
int el_verify_pack(char *out, int cap, const char *callsign, const char *ip);

/* ---------- an EchoLink proxy ---------- */

/* After the proxy's 8-byte nonce: the callsign, \n, and the MD5 of the
 * password and the nonce. The length. */
int el_px_auth(uint8_t *out, int cap, const char *callsign, const char *password, const uint8_t nonce[8]);
enum el_px { EL_PX_TCP_OPEN = 1, EL_PX_TCP_DATA, EL_PX_TCP_CLOSE, EL_PX_TCP_STATUS, EL_PX_UDP_DATA, EL_PX_UDP_CONTROL, EL_PX_SYSTEM };
#define EL_PX_HEAD 9              /* type, address, length */
#define EL_PX_BAD_PASSWORD 1      /* a SYSTEM block's byte */
#define EL_PX_ACCESS_DENIED 2
/* a message block: type, the far end's address, the data. The length, or -1 if it does not fit. */
int el_px_pack(uint8_t *out, int cap, int type, struct in_addr ip, const void *data, int len);
/* the block at p: its length with the type, address and data, 0 if it is not all
 * there yet, -1 if it is longer than max */
int el_px_unpack(const uint8_t *p, int len, int max, int *type, struct in_addr *ip, const uint8_t **data, int *dlen);

/* ---------- EchoLink's public proxies ---------- */

/* the list as EchoLink's own program reads it: a web page, nearest to the asker first */
#define EL_PROXY_LIST_URL "https://www.echolink.org/proxylist.jsp"
#define EL_PROXIES 24             /* the nearest ready ones kept */
#define EL_PROXY_PUBLIC "PUBLIC"  /* every public proxy's password */
struct el_proxy { char name[32]; char host[64]; int port; };
/* The proxies the page shows Ready, in its order: how many, up to max. Each row of its
 * table is name, host, port, last updated, status, version, comments. */
int el_proxy_parse(const char *html, struct el_proxy *out, int max);

/* ---------- the client ---------- */

struct elnet_cfg {
    char host[64];                /* the addressing server */
    int port;                     /* its TCP port: 5200 */
    char callsign[16];            /* the station's, as validated by EchoLink */
    char password[64];
    char name[40];                /* the operator's name, sent with the callsign */
    char location[32];            /* told to the addressing server */
    char node[EL_CALL_MAX + 1];   /* the node to hold a QSO with, by callsign; empty: wait for calls */
    int rtp_port;                 /* ours: 5198, RTCP the next; another for testing */
    int peer_port;                /* the node's: 5198 */
    int plain_login;              /* the old login, which sends the password as it is */
    int accept_calls;             /* answer a station that calls us, when not in a QSO */
    char proxy_host[64];          /* an EchoLink proxy to go through, or "" */
    int proxy_port;               /* 8100 */
    char proxy_password[64];      /* PUBLIC for a public proxy */
    /* a public proxy, chosen here: the nearest few first, each tried in turn until one
     * takes us; proxy_host is the one in use. None in the list: direct */
    int proxy_auto;
    int nproxies;
    struct el_proxy proxies[EL_PROXIES];
};

typedef void (*elnet_audio_fn)(void *ctx, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES]);
typedef void (*elnet_text_fn)(void *ctx, enum el_text kind, const char *text);
/* a station called us: accepted (logged in), or not, and why */
typedef void (*elnet_caller_fn)(void *ctx, const char *callsign, const char *name, int accepted, const char *why);

struct elnet {
    struct elnet_cfg cfg;
    int step;
    enum net_link link;
    int rtp, rtcp;                /* UDP, bound to our ports; -1 through a proxy */
    /* the proxy */
    int px, px_state;
    uint8_t pxin[16384], pxout[32768];
    int pxinn, pxoutn;
    /* the addressing server: one request at a time, direct (tcp) or through the proxy */
    int tcp, req, req_open, req_stage;
    char tx[768];
    int txn, txoff;
    char rx[4096];
    int rxn;
    long long req_deadline;
    char login_status[8], want_status[8];
    int login_then, logged_in;
    char challenge[64];
    struct sockaddr_in dir;       /* the addressing server */
    /* the QSO */
    struct in_addr peer;          /* the node, or the station that called us */
    int incoming;                 /* the QSO is one a station started */
    struct in_addr caller;        /* a station that called, being checked */
    struct el_peer caller_who;
    uint32_t ssrc;
    uint16_t seq;
    int tries;
    long long deadline, deadline_login, retry_at, next_keep, next_ping, last_rx;
    int retry_ms;
    int pi, ptried;               /* a public proxy: the one in use, and how many failed since one last took us */
    struct el_peer who;           /* the node, as its SDES says */
    unsigned long rx_packets, tx_packets;
    net_link_fn on_link;
    elnet_audio_fn on_audio;
    elnet_text_fn on_text;
    elnet_caller_fn on_caller;
    void *ctx;
};

/* A link down with this code is not an error: logged in, no QSO, waiting for calls */
#define EL_LISTENING "echolink.listening"

void elnet_init(struct elnet *n);
/* log in and connect to cfg->node, or with no node wait for calls */
void elnet_start(struct elnet *n, const struct elnet_cfg *cfg, long long now_us);
void elnet_stop(struct elnet *n);   /* BYE if in a QSO, and OFF to the addressing server */
/* the public proxy in use, or NULL (none, or one the code plug names) */
const struct el_proxy *elnet_public_proxy(const struct elnet *n);
/* end the QSO (BYE) and wait for calls, still logged in */
void elnet_disconnect(struct elnet *n, long long now_us);
/* its sockets, for poll(): up to 4 entries from p; the count */
#define ELNET_FDS 4
int elnet_poll(const struct elnet *n, struct pollfd *p);
/* after poll(): the entries elnet_poll() gave */
void elnet_events(struct elnet *n, const struct pollfd *p, int count, long long now_us);
void elnet_tick(struct elnet *n, long long now_us);
/* 1 while a request to the addressing server is open, such as the OFF elnet_stop() sends */
int elnet_busy(const struct elnet *n);
/* 1 in a QSO, or calling a node */
int elnet_in_qso(const struct elnet *n);
/* Four GSM frames to the node. 0, or -1 if the QSO is not up. */
int elnet_send_audio(struct elnet *n, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES]);
#endif
