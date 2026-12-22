// SPDX-License-Identifier: AGPL-3.0-or-later
/* allstar: AllStarLink as an app, and the client device ("allstar-net") that
 * connects to one node.
 *
 * Ported to C from the owner's esp32-allstar host (GPL-3.0-or-later): its
 * IAX2 client (core/iax2.h), App Authentication (core/appauth.h, the token
 * request in main/token_http.cpp), G.711 (core/g711.h), the node lookup
 * (core/node_proto.h, main/node_net.cpp) and the link text handling
 * (core/bridge.h). That code was written from AllStarLink's documentation and
 * app_rpt's source; see its PLAN-node-mode.md.
 *
 * An app does not register as a node and has no node number of its own:
 *   - App Authentication (ASL002): for each call, the portal callsign and
 *     password are POSTed over HTTPS to api.allstarlink.org for a one-time
 *     token; the call's calling name is then "TOKEN/CALLSIGN". The node checks
 *     the token with the same API. Or a fixed IAX user and secret the node has
 *     given us, with MD5 authentication.
 *   - The node's address: DNS SRV _iax._udp.NODE.nodes.allstarlink.org and
 *     the target's A record, or a host and port given for a private node.
 *   - The call: IAX2 (RFC 5456) to the node's "allstar-public" user with the
 *     node's number as the calling number: NEW with a call token, ACCEPT,
 *     G.711 voice both ways in 20 ms frames, RADIO_KEY and RADIO_UNKEY, text
 *     frames. app_rpt's "!NEWKEY1!" is answered, so the node sends voice only
 *     while it is transmitting to us.
 *
 * The lookup and the token request block, so they run on a thread of their
 * own; the rest does not. */
#ifndef RADIO_ALLSTAR_H
#define RADIO_ALLSTAR_H
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include "net.h"

#define AS_FRAME 160              /* 8 kHz samples in a voice frame: 20 ms, one G.711 byte each */
#define AS_IAX_PORT 4569
#define AS_API_URL "https://api.allstarlink.org/v1/appauth/request"
#define AS_CA_FILE "/etc/ssl/certs/ca-certificates.crt"
#define AS_NODE_MAX 7             /* digits in a node number */

enum { AS_FMT_ULAW = 0x04, AS_FMT_ALAW = 0x08 };

/* ---------- G.711 ---------- */
uint8_t as_ulaw(int16_t pcm);
int16_t as_unulaw(uint8_t u);
uint8_t as_alaw(int16_t pcm);
int16_t as_unalaw(uint8_t a);

/* ---------- names and numbers ---------- */
int as_callsign_ok(const char *c);   /* the API's: 1 to 64 letters and digits */
int as_node_ok(const char *n);       /* 1 to 7 digits */
/* a version 4 UUID from 16 random bytes, kept once made (App Authentication's client-id) */
void as_uuid4(const uint8_t r[16], char out[37]);
int as_uuid_ok(const char *s);

/* ---------- App Authentication ---------- */
/* the token request's JSON body; the length, or -1 */
int as_token_request(char *out, int cap, const char *callsign, const char *password, const char *client_id);
/* 0 with the token from the API's answer, or -1 with why: the API answers 200 for a refusal too */
int as_token_parse(const char *body, int len, char *token, int tn, char *why, int wn);

/* ---------- the node's address in DNS ---------- */
/* _iax._udp.NODE.nodes.allstarlink.org */
void as_srv_name(const char *node, char *out, int n);
/* a DNS answer: the best SRV record (lowest priority, then highest weight): its target and
 * port, and the target's address if the answer has its A record (else 0). 1 if there is
 * one, 0 if none (or the name does not exist), -1 if the answer cannot be read. */
int as_srv_parse(const uint8_t *msg, int len, char *target, int tn, int *port, struct in_addr *addr);

/* ---------- HTTP ---------- */
/* POST body to url (http:// or https://, the latter checked against ca_file), and the
 * answer's body. Blocks, for up to about 15 s. The HTTP status, or -1 with why. */
int as_http_post(const char *url, const char *body, const char *ca_file, char *out, int on, char *why, int wn);
/* GET url, the same way: also used for the DMR ID lookups (dmrid.c) */
int as_http_get(const char *url, const char *ca_file, char *out, int on, char *why, int wn);

/* ---------- app_rpt's text frames ---------- */
enum as_text { AS_TEXT_OTHER, AS_TEXT_NEWKEY, AS_TEXT_NEWKEY1, AS_TEXT_DISCONNECT, AS_TEXT_LINKS };
enum as_text as_text_kind(const char *t, int len);

/* ---------- IAX2 ---------- */

enum iax_state { IAX_IDLE, IAX_CONNECTING, IAX_AUTH, IAX_UP, IAX_CLOSING, IAX_CLOSED };
#define IAX_PENDING 48            /* reliable frames not yet acknowledged */
#define IAX_FRAME_MAX 600

struct iax_cfg {
    char username[32];            /* the node's IAX user: allstar-public */
    char secret[64];              /* its secret: allstar */
    char calling_name[128];       /* App Authentication: TOKEN/CALLSIGN */
    char calling_number[16];      /* for allstar-public: the node to connect to */
    char called_number[16];       /* normally empty: the node's "s" extension */
    uint32_t format;              /* AS_FMT_ULAW */
};

struct iax_pending {
    uint8_t frame[IAX_FRAME_MAX];
    int len;
    uint8_t oseq;
    uint32_t sent_at, interval;
    int tries;
};

struct iax {
    struct iax_cfg cfg;
    enum iax_state state;
    uint16_t scall, dcall;
    uint32_t start;
    uint8_t oseq, iseq;
    struct iax_pending pending[IAX_PENDING];
    int npending;
    uint32_t format, rx_format;
    uint32_t last_rx, last_ping;
    int sent_new;
    uint8_t token[256];
    int token_len;
    int peer_keyed;
    int talk, full_next, have_voice_ts;
    uint32_t voice_ts, last_voice_ts, last_full_voice_ts;
    uint32_t rx_ts_high, rx_last_ts;
    char why[96];                 /* why it closed */
    int by_peer;                  /* the node ended it (HANGUP, REJECT, busy), rather than the network */
    unsigned long frames_in, frames_out, retransmits, bad_frames, voice_in, voice_out;
    void (*send)(void *ctx, const uint8_t *d, int len);
    void (*on_state)(void *ctx, enum iax_state st, const char *why);
    void (*on_voice)(void *ctx, uint32_t format, const uint8_t *d, int len);
    void (*on_key)(void *ctx, int keyed);
    void (*on_text)(void *ctx, const char *text, int len);
    void *ctx;
};

/* place the call; scall is our call number, 1 to 32767; now in ms */
void iax_connect(struct iax *x, const struct iax_cfg *cfg, uint16_t scall, uint32_t now);
void iax_poll(struct iax *x, uint32_t now);        /* a few times a second */
void iax_datagram(struct iax *x, const uint8_t *d, int n, uint32_t now);
int iax_voice(struct iax *x, const uint8_t *d, int len, uint32_t now);   /* 0, or -1 if not up */
void iax_end_talk(struct iax *x);                  /* the next voice frame starts a new spurt */
void iax_key(struct iax *x, int keyed, uint32_t now);
void iax_text(struct iax *x, const char *t, uint32_t now);
void iax_hangup(struct iax *x, uint32_t now);
/* MD5 authentication: the hex digest of challenge and secret */
void iax_md5_result(const char *challenge, int clen, const char *secret, char out[33]);

/* ---------- the client device ---------- */

struct asnet_cfg {
    char callsign[16];            /* the portal callsign: also the calling name with a fixed user */
    char password[64];            /* the portal password (App Authentication) */
    int app_auth;                 /* 1: App Authentication; 0: a fixed IAX user the node gave us */
    char iax_user[32];            /* allstar-public */
    char iax_secret[64];          /* allstar, or the fixed user's */
    char client_id[40];           /* a UUID kept for this app */
    char token_url[160];          /* AS_API_URL, or another for testing */
    char ca_file[128];            /* AS_CA_FILE */
    char node[AS_NODE_MAX + 1];   /* the node to connect to */
    char host[64];                /* its address for a private node, or "": DNS */
    int port;                     /* 4569 */
};

typedef void (*asnet_audio_fn)(void *ctx, const int16_t *pcm, int n);
typedef void (*asnet_text_fn)(void *ctx, const char *text);

struct asnet {
    struct asnet_cfg cfg;
    int step;
    enum net_link link;
    struct iax iax;
    int fd;                       /* UDP, connected to the node */
    /* the lookup and token, on a thread of their own: it owns its job and hands it back
     * through the pipe; one that comes back after a stop or a new start is dropped */
    void *job;
    int pipe[2];
    uint16_t next_call;
    uint32_t retry_at, up_since;
    int failures, was_up, newkey_sent, tx_keyed;
    long long node_keyed_at;      /* the node is keyed (RADIO_KEY), or 0 */
    char links[256];              /* the node's link list, as it last sent it */
    asnet_audio_fn on_audio;
    asnet_text_fn on_text;
    net_link_fn on_link;
    void *ctx;
};

void asnet_init(struct asnet *a);
void asnet_start(struct asnet *a, const struct asnet_cfg *cfg, long long now_us);
void asnet_stop(struct asnet *a);   /* hang up */
#define ASNET_FDS 2
int asnet_poll(const struct asnet *a, struct pollfd *p);
void asnet_events(struct asnet *a, const struct pollfd *p, int count, long long now_us);
void asnet_tick(struct asnet *a, long long now_us);
/* 20 ms of speech, keyed first; 0, or -1 if the call is not up */
int asnet_send(struct asnet *a, const int16_t pcm[AS_FRAME], long long now_us);
void asnet_unkey(struct asnet *a, long long now_us);   /* the end of a transmission */
#endif
