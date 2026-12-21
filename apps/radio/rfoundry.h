// SPDX-License-Identifier: AGPL-3.0-or-later
/* rfoundry: a RadioFoundry radio on its serial host port (the programming
 * cable of a DM-32UV and the other radios without USB), driven from here as
 * a control head. Written from RadioFoundry's specifications (debuglink.md,
 * ppp.md, usb-audio.md 9.1, usrp-adpcm.md 5):
 *
 *   1. its debug link on the cable (VERSION): a RadioFoundry radio, which;
 *   2. PPP on the same cable (rfppp.h): the radio is 12.<DMR ID>, we are 13.<DMR ID>;
 *   3. the debug link over UDP 3334: the radio's state (GET_VIEW) and requests
 *      (RADIO: channel, zone, VFO, talk target, power, squelch, monitor);
 *   4. USRP over UDP: what the radio receives, as IMA ADPCM frames with
 *      keyup while it hears something (COS); frames we send with keyup key
 *      its transmitter, DMR to the channel's talk target, and FM on a radio
 *      whose board has FM transmit audio. One without refuses FM frames and
 *      counts them (usrp.refused): tx_refused says so during the transmission,
 *      fm_refused (or dmr_refused, by the mode it was sent in) for the rest of
 *      the link. A radio whose DMR modem keeps the voice (dmr.modem_voice=1,
 *      the radios without a PCM stream of their own since RadioFoundry 2062)
 *      links FM alone: DMR is silent to us and refused from us, said before
 *      the press. A firmware built without USRP
 *      (usrp.built=0, the default on HR_C7000 radios since RadioFoundry 1402)
 *      links neither way: view.usrp_built 0, asked once the link is up.
 *
 * Non-blocking, as ambe.h: feed it what the port says with rf_read() and call
 * rf_tick() every few ms. The view comes back through on_view, received
 * speech through on_pcm, the link through on_link. */
#ifndef RADIO_RFOUNDRY_H
#define RADIO_RFOUNDRY_H
#include <stddef.h>
#include <stdint.h>
#include "rfppp.h"

#define RF_SAMPLES 160                 /* 20 ms at 8000 a second */
#define RF_USRP_HEADER 32
#define RF_ADPCM_BYTES 84              /* state (4) and 160 codes (80) */
#define RF_USRP_RADIO_PORT 34001       /* the radio listens here */
#define RF_USRP_PEER_PORT 32001        /* and sends here */
#define RF_DL_PORT 3334                /* the debug link over UDP */
#define RF_DL_LOCAL_PORT 33340
#define RF_DL_REQ_MAX 64
#define RF_DL_REPLY_MAX 1024
#define RF_USRP_VOICE 0
#define RF_USRP_ADPCM 5

/* ---------- the pieces, for tests and the test radio ---------- */

/* IMA / DVI ADPCM as usrp-adpcm.md 5 frames it: the coder state before the
 * first sample, then 160 codes, the earlier in the low nibble */
struct rf_adpcm { int pred; int index; };
void rf_adpcm_encode(struct rf_adpcm *st, const int16_t *pcm, uint8_t out[RF_ADPCM_BYTES]);
void rf_adpcm_decode(const uint8_t in[RF_ADPCM_BYTES], int16_t *pcm);

/* a USRP datagram: the 32-byte header (big-endian words), then the payload. Its length. */
size_t rf_usrp_build(uint8_t *out, uint32_t seq, int keyup, int type, const uint8_t *payload, size_t n);
/* 0 and the fields, or -1 if it is not USRP */
int rf_usrp_parse(const uint8_t *b, size_t n, uint32_t *seq, int *keyup, int *type, const uint8_t **payload, size_t *pn);

/* the debug link's frame: A5 5A, command, sequence, length (LE), payload, CRC-16/CCITT-FALSE (LE) */
uint16_t rf_crc16(const uint8_t *b, size_t n);
size_t rf_dl_build(uint8_t *out, uint8_t cmd, uint8_t seq, const uint8_t *payload, size_t n);
struct rf_dl_rx { uint8_t b[RF_DL_REPLY_MAX + 16]; size_t n; };
/* one byte of a stream: 1 when it completes a good frame (then cmd, seq and the payload) */
int rf_dl_take(struct rf_dl_rx *r, uint8_t c, uint8_t *cmd, uint8_t *seq, const uint8_t **payload, size_t *pn);
/* a whole frame in one buffer (a UDP datagram): 1 if good */
int rf_dl_parse(const uint8_t *b, size_t n, uint8_t *cmd, uint8_t *seq, const uint8_t **payload, size_t *pn);
/* the value of key in key=value lines, or 0 */
int rf_kv(const char *text, size_t n, const char *key, char *out, size_t on);

#define RF_CMD_VERSION 0x02
#define RF_CMD_GET_VIEW 0x09
#define RF_CMD_RADIO 0x0A
#define RF_VIEW_USRP 18

/* RADIO operations (debuglink.md 3.8) */
enum {
    RF_OP_CHANNEL_STEP = 1, RF_OP_ZONE_POS = 2, RF_OP_ZONE = 3, RF_OP_VFO = 4, RF_OP_VFO_SET = 5, RF_OP_VFO_STEP = 6,
    RF_OP_POWER = 7, RF_OP_SQUELCH = 8, RF_OP_MONITOR = 11, RF_OP_DMR_TARGET = 15, RF_OP_DMR_TARGET_CLEAR = 18,
    RF_OP_PPP = 28, RF_OP_VOLUME = 30
};

/* ---------- the radio ---------- */

/* what the radio says of itself (GET_VIEW), as much as a control head shows */
struct rf_view {
    int have;                          /* the core section has come */
    char state[12];                    /* idle, rx, tx, tx_denied */
    char mode[8];                      /* fm, dmr, p25, nxdn */
    char tx_deny[20];                  /* none, rx_only, band, ... */
    int can_tx, vfo;
    int zone_index, zone_pos, zone_size, zone_count, channel_number;
    char zone_name[32], channel_name[32], power_name[16];
    long long rx_hz, tx_hz;
    int squelch, monitor, rssi_dbm;
    /* DMR: the talk target, and the call heard */
    unsigned target_id; int target_private; char target_name[32];
    int modem_voice;                   /* dmr.modem_voice: the DMR voice stays in the radio's modem, not on USRP */
    int target_fresh;                  /* the talk target has been read since the channel last changed */
    long long chan_key;                /* what the channel was: a change makes the talk target stale */
    int call_have; unsigned call_src, call_dst; int call_group, call_to_us;
    char call_src_name[32], call_dst_name[32];
    int battery_pct;                   /* -1: not known */
    /* USRP (section 18): the peer's keyup as the radio saw it, whether it transmits for us, refusals; and whether
     * its firmware has USRP at all (usrp.built=0 alone when not: CONFIG_NET_USRP, off by default on HR_C7000 radios) */
    int usrp_have, usrp_built, usrp_keyed, usrp_tx;
    long usrp_refused;
};

enum rf_state { RF_CLOSED, RF_PROBING, RF_PPP, RF_UP, RF_FAILED };

typedef void (*rf_link_fn)(void *ctx, enum rf_state st, const char *why);
typedef void (*rf_view_fn)(void *ctx);
typedef void (*rf_pcm_fn)(void *ctx, const int16_t *pcm, int n);
typedef void (*rf_cos_fn)(void *ctx, int on);

#define RF_QUEUE 12

struct rf {
    enum rf_state state;
    int fd;
    struct ppp ppp;
    struct rf_dl_rx dlrx;              /* the debug link on the cable, before PPP */
    struct rf_dl_rx udprx;             /* and over UDP: a byte stream there too, a reply split into datagrams of 512 */
    uint8_t seq;
    long long deadline, now;
    int probes;
    char board[32], version[48], why[64];
    unsigned dmr_id;
    /* requests over UDP, one at a time */
    struct { uint8_t cmd, n; uint8_t payload[RF_DL_REQ_MAX]; int section; } q[RF_QUEUE];
    int qn;
    int waiting; uint8_t wait_seq, wait_cmd; int wait_section; long long wait_at; int wait_tries;
    long long poll_at; unsigned poll_n;
    /* FM transmit: one look at the usrp section during it (a radio that took the frames answers nothing then) */
    int tx_probed, tx_refused, fm_refused, dmr_refused;
    char tx_mode[8];                   /* the mode a transmission was keyed in: a refusal is that mode's */
    /* USRP */
    uint32_t tx_seq;
    struct rf_adpcm enc;
    int keyed, cos, usrp_type;
    long long rx_at, keyed_at;
    unsigned long rx_frames, tx_frames, bad;
    struct rf_view view;
    rf_link_fn on_link;
    rf_view_fn on_view;
    rf_pcm_fn on_pcm;
    rf_cos_fn on_cos;
    void *ctx;
};

void rf_init(struct rf *r);
/* the port, set to 115200 8N1 raw; fd stays the caller's */
void rf_start(struct rf *r, int fd, long long now_ms);
/* the port is readable: -1 when it has gone */
int rf_read(struct rf *r, long long now_ms);
void rf_tick(struct rf *r, long long now_ms);
/* a RADIO request (op and its arguments, little-endian): queued; 0, or -1 if the link is not up */
int rf_radio(struct rf *r, int op, const uint8_t *args, size_t n);
int rf_radio8(struct rf *r, int op, int v);
int rf_radio16(struct rf *r, int op, unsigned v);
int rf_radio32(struct rf *r, int op, uint32_t v);
/* 20 ms of speech to send with keyup 1, or (pcm NULL) the keyup 0 that unkeys */
int rf_send(struct rf *r, const int16_t *pcm);
/* hang up: LCP Terminate, so the cable goes back to the radio's serial protocols */
void rf_stop(struct rf *r);
const char *rf_state_name(enum rf_state st);
/* the frequency as a channel display has it: 438.8000 */
void rf_mhz(long long hz, char *out, size_t n);
#endif
