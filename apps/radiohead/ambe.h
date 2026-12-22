// SPDX-License-Identifier: AGPL-3.0-or-later
/* ambe: a DVSI AMBE-3000 or AMBE-3003 vocoder chip in packet mode over a
 * serial port, as in a DVstick 30 or 33. Non-blocking: feed it what the port
 * says with ambe_read() and call ambe_tick() now and then; results come back
 * through callbacks. Channel data is the 72-bit AMBE+2 frame of DMR (rate 33,
 * with FEC), as it is carried in a DMR voice burst (and, repacked, in YSF);
 * or, with dstar set before starting, D-STAR's 72-bit AMBE (2400 bit/s with
 * FEC to 3600), set with RATEP as DVSI's manual gives it.
 *
 * The chip answers every packet in the order it was sent, one channel at a
 * time, so a frame sent for encoding or decoding comes back as one result.
 *
 * The same packets go to an AMBEserver over UDP, one to a datagram, the
 * answer coming back to the sender: fd is then a connected UDP socket
 * (ambe_start_net). AMBEserverPP gives each client a virtual AMBE-3000R of
 * its own and frees it after a minute of silence, which would undo the
 * rate set; so an idle link asks the chip what it is now and then, which
 * also notices a server that has gone. */
#ifndef RADIO_AMBE_H
#define RADIO_AMBE_H
#include <stdint.h>

#define AMBE_SAMPLES 160          /* 20 ms at 8000 a second */
#define AMBE_BYTES 9              /* 72 bits */
#define AMBE_MAX_CH 3

enum ambe_state { AMBE_CLOSED, AMBE_RESETTING, AMBE_CONFIG, AMBE_READY, AMBE_FAILED };

struct ambe;
typedef void (*ambe_pcm_fn)(void *ctx, int ch, const int16_t *pcm, int n);   /* decoded speech */
typedef void (*ambe_bits_fn)(void *ctx, int ch, const uint8_t *bits);        /* encoded AMBE_BYTES */
typedef void (*ambe_state_fn)(void *ctx, enum ambe_state st, const char *why);

struct ambe {
    int fd;
    enum ambe_state state;
    int channels;                  /* 3 for an AMBE-3003, 1 for an AMBE-3000 */
    int net;                       /* an AMBEserver over UDP, not a serial port */
    int dstar;                     /* D-STAR's rate, not DMR's: set before starting */
    long long last_tx;             /* when a packet last went: an idle AMBEserver is asked something */
    char product[24], version[64];
    long long deadline_us;         /* the answer to the last control packet is due */
    int step;                      /* where configuration is */
    int inflight;                  /* packets sent and not answered */
    long long sent_at;             /* when the oldest of those was sent */
    unsigned char rx[1024];
    int rx_len;
    unsigned long frames_in, frames_out, errors;
    ambe_pcm_fn on_pcm;
    ambe_bits_fn on_bits;
    ambe_state_fn on_state;
    void *ctx;
};

/* Set the port to 460800 8N1 raw and start: reset, ask what it is, rate 33 on
 * each channel. fd stays the caller's. */
void ambe_start(struct ambe *a, int fd);
/* The same over a connected UDP socket to an AMBEserver. */
void ambe_start_net(struct ambe *a, int fd);
/* the channel to decode on: a third on an AMBE-3003, else the one there is,
 * shared with encoding (the answers differ in kind, so they cannot be confused) */
static inline int ambe_dec_channel(const struct ambe *a) { return a->channels > 2 ? 2 : 0; }
/* fd is readable: take what is there. -1: the port has gone. */
int ambe_read(struct ambe *a, long long now_us);
/* Time limits; call at least every 100 ms. */
void ambe_tick(struct ambe *a, long long now_us);
/* 0, or -1 if not ready or the write failed. */
int ambe_encode(struct ambe *a, int ch, const int16_t *pcm);      /* AMBE_SAMPLES */
int ambe_decode(struct ambe *a, int ch, const uint8_t *bits);     /* AMBE_BYTES */
void ambe_stop(struct ambe *a);
const char *ambe_state_name(enum ambe_state st);

/* Packets, for tests. Each returns the packet's length in out. */
int ambe_pkt_control(unsigned char *out, const unsigned char *fields, int n);
int ambe_pkt_speech(unsigned char *out, int ch, const int16_t *pcm, int n);
int ambe_pkt_channel(unsigned char *out, int ch, const uint8_t *bits, int nbits);
#endif
