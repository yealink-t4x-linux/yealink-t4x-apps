// SPDX-License-Identifier: AGPL-3.0-or-later
/* rfppp: PPP over a serial line, and the IPv4 and UDP over it, as small as
 * a link to one radio needs: RFC 1662 framing (flags, escapes, FCS-16,
 * ACCM), RFC 1661 LCP (ACCM, Magic-Number, MRU; echoes; terminate) and
 * RFC 1332 IPCP (IP-Address). Written from the RFCs and RadioFoundry's
 * ppp.md. One engine for either end: the host's (the phone: it takes the
 * address the radio gives it) or the radio's (fixed addresses, the peer
 * Nak'd to its own), the second for the test radio (tools/rfradio.c).
 * No allocation, no timers of its own: feed it bytes and call ppp_tick(). */
#ifndef RADIO_RFPPP_H
#define RADIO_RFPPP_H
#include <stddef.h>
#include <stdint.h>

#define PPP_MRU 1500
#define PPP_FRAME_MAX (PPP_MRU + 8)

enum ppp_layer_state { PL_CLOSED, PL_REQ_SENT, PL_ACK_RCVD, PL_ACK_SENT, PL_OPENED };

struct ppp_layer {
    enum ppp_layer_state st;
    uint8_t id;                    /* our last Configure-Request's */
    int tries;
    long long timer;               /* when to send it again; 0: not running */
    uint32_t rejected;             /* options the peer rejected: not asked for again */
};

struct ppp;
typedef void (*ppp_write_fn)(void *ctx, const uint8_t *b, size_t n);
typedef void (*ppp_udp_fn)(void *ctx, uint32_t src, uint16_t sport, uint16_t dport, const uint8_t *data, size_t n);
typedef void (*ppp_state_fn)(void *ctx, int up, const char *why);

struct ppp {
    int radio;                     /* 1: the radio's end */
    uint32_t my_ip, peer_ip;       /* host byte order; 0: not yet known */
    uint32_t magic, peer_magic;
    uint32_t tx_accm, rx_accm;     /* what we escape going out; what we take bare coming in */
    uint32_t want_accm;            /* the map we ask for */
    int lcp_up, ipcp_up, ended;
    struct ppp_layer lcp, ipcp;
    long long last_rx, echo_at;
    uint8_t echo_id;
    uint16_t ip_id;
    /* receive */
    uint8_t rx[PPP_FRAME_MAX];
    size_t rx_n;
    int esc, in_frame;
    unsigned long frames_in, frames_out, bad_fcs, dropped;
    ppp_write_fn write;
    ppp_udp_fn on_udp;
    ppp_state_fn on_state;
    void *ctx;
};

void ppp_init(struct ppp *p, int radio_end, uint32_t magic);
/* start actively: our LCP Configure-Request now, again every 3 s */
void ppp_open(struct ppp *p, long long now_ms);
void ppp_input(struct ppp *p, const uint8_t *b, size_t n, long long now_ms);
void ppp_tick(struct ppp *p, long long now_ms);
/* LCP Terminate-Request: the peer goes back to its serial protocols */
void ppp_close(struct ppp *p);
/* IPv4 and IPCP both open */
static inline int ppp_up(const struct ppp *p) { return p->lcp_up && p->ipcp_up; }
/* one UDP datagram from our address; 0, or -1 if the link is not up */
int ppp_send_udp(struct ppp *p, uint32_t dst, uint16_t sport, uint16_t dport, const void *data, size_t n);

/* for tests and the radio's end */
uint16_t ppp_fcs16(uint16_t fcs, const uint8_t *b, size_t n);
void ppp_ip_str(uint32_t ip, char *out, size_t n);
#endif
