// SPDX-License-Identifier: AGPL-3.0-or-later
/* ambe: a DVSI AMBE-3000/3003 in packet mode. See ambe.h.
 *
 * A packet is 0x61, a 16-bit big-endian length of what follows the type, a
 * type (0 control, 1 channel data, 2 speech), then fields. The chip starts
 * with parity on: each packet ends with field 0x2F and the XOR of every byte
 * after 0x61 up to and including that 0x2F. On an AMBE-3003 each field list
 * for one channel begins with that channel's field, 0x40 to 0x42. */
#include <errno.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "ambe.h"

#define START 0x61
#define T_CONTROL 0x00
#define T_CHANNEL 0x01
#define T_SPEECH 0x02
#define F_SPCHD 0x00
#define F_CHAND 0x01
#define F_ECMODE 0x05
#define F_DCMODE 0x06
#define F_RATET 0x09
#define F_RATEP 0x0A
#define F_INIT 0x0B
#define F_PARITY 0x2F
#define F_PRODID 0x30
#define F_VERSTRING 0x31
#define F_RESET 0x33
#define F_READY 0x39
#define F_CHANNEL0 0x40
/* RATEP for D-STAR: AMBE 2400 with FEC to 3600, as DVSI's manual and every D-STAR dongle have it */
static const unsigned char RATEP_DSTAR[12] = {0x01, 0x30, 0x07, 0x63, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48};
#define RATE_DMR 33              /* AMBE+2, 2450 bit/s speech with FEC to 3600: DMR's */

#define CONTROL_MS 1500          /* an answer to a control packet */
#define DATA_MS 1000             /* an answer to speech or channel data */
#define RESETS 3
#define KEEPALIVE_MS 20000       /* an AMBEserver idle this long is asked something: AMBEserverPP frees a chip after 60 s */

static void finish(unsigned char *p, int len_after_type_fields)
{
    /* p[0..3] is the header; fields from p[4] for len bytes, parity added here */
    int n = 4 + len_after_type_fields;
    p[n++] = F_PARITY;
    int length = n - 4 + 1;   /* fields, the parity field and its byte */
    p[1] = (unsigned char)(length >> 8);
    p[2] = (unsigned char)length;
    unsigned char x = 0;
    for (int i = 1; i < n; i++) x ^= p[i];
    p[n] = x;
}

int ambe_pkt_control(unsigned char *out, const unsigned char *fields, int n)
{
    out[0] = START; out[3] = T_CONTROL;
    memcpy(out + 4, fields, (size_t)n);
    finish(out, n);
    return 4 + n + 2;
}

int ambe_pkt_speech(unsigned char *out, int ch, const int16_t *pcm, int n)
{
    int k = 4;
    out[0] = START; out[3] = T_SPEECH;
    if (ch >= 0) out[k++] = (unsigned char)(F_CHANNEL0 + ch);
    out[k++] = F_SPCHD;
    out[k++] = (unsigned char)n;
    for (int i = 0; i < n; i++) {
        out[k++] = (unsigned char)((uint16_t)pcm[i] >> 8);
        out[k++] = (unsigned char)pcm[i];
    }
    finish(out, k - 4);
    return k + 2;
}

int ambe_pkt_channel(unsigned char *out, int ch, const uint8_t *bits, int nbits)
{
    int k = 4, nb = (nbits + 7) / 8;
    out[0] = START; out[3] = T_CHANNEL;
    if (ch >= 0) out[k++] = (unsigned char)(F_CHANNEL0 + ch);
    out[k++] = F_CHAND;
    out[k++] = (unsigned char)nbits;
    memcpy(out + k, bits, (size_t)nb);
    k += nb;
    finish(out, k - 4);
    return k + 2;
}

const char *ambe_state_name(enum ambe_state st)
{
    switch (st) {
    case AMBE_CLOSED: return "closed";
    case AMBE_RESETTING: return "resetting";
    case AMBE_CONFIG: return "configuring";
    case AMBE_READY: return "ready";
    case AMBE_FAILED: return "failed";
    }
    return "?";
}

static long long mono_us(void);

static void set_state(struct ambe *a, enum ambe_state st, const char *why)
{
    a->state = st;
    if (a->on_state) a->on_state(a->ctx, st, why);
}

static int put(struct ambe *a, const unsigned char *p, int n)
{
    a->last_tx = mono_us();
    while (n > 0) {
        ssize_t w = write(a->fd, p, (size_t)n);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) { usleep(1000); continue; }
            return -1;
        }
        p += w; n -= (int)w;
    }
    return 0;
}

static void control(struct ambe *a, const unsigned char *fields, int n, long long now)
{
    unsigned char p[128];
    int len = ambe_pkt_control(p, fields, n);
    if (put(a, p, len) < 0) { set_state(a, AMBE_FAILED, "write failed"); return; }
    a->deadline_us = now + CONTROL_MS * 1000LL;
}

static void send_reset(struct ambe *a, long long now)
{
    static const unsigned char f[] = {F_RESET};
    a->rx_len = 0;
    a->inflight = 0;
    control(a, f, sizeof f, now);
}

static void configure(struct ambe *a, long long now)
{
    unsigned char f[64];
    int n = 0;
    if (a->step == 0) {
        f[n++] = F_PRODID;
        f[n++] = F_VERSTRING;
    } else {
        for (int ch = 0; ch < a->channels; ch++) {
            if (a->channels > 1) f[n++] = (unsigned char)(F_CHANNEL0 + ch);
            if (a->dstar) { f[n++] = F_RATEP; memcpy(f + n, RATEP_DSTAR, sizeof RATEP_DSTAR); n += (int)sizeof RATEP_DSTAR; }
            else { f[n++] = F_RATET; f[n++] = RATE_DMR; }
            f[n++] = F_INIT; f[n++] = 3;   /* encoder and decoder */
        }
    }
    control(a, f, n, now);
}

void ambe_start(struct ambe *a, int fd)
{
    struct termios t;
    a->fd = fd;
    a->net = 0;
    a->rx_len = 0;
    a->inflight = 0;
    a->step = 0;
    a->channels = 1;
    a->product[0] = a->version[0] = 0;
    a->frames_in = a->frames_out = a->errors = 0;
    if (tcgetattr(fd, &t) == 0) {
        cfmakeraw(&t);
        t.c_cflag &= ~(CSTOPB | PARENB | CRTSCTS);
        t.c_cflag |= CS8 | CLOCAL | CREAD;
        t.c_cc[VMIN] = 0;
        t.c_cc[VTIME] = 0;
        cfsetispeed(&t, B460800);
        cfsetospeed(&t, B460800);
        tcsetattr(fd, TCSANOW, &t);
    }
    tcflush(fd, TCIOFLUSH);
    a->state = AMBE_RESETTING;
    a->step = RESETS;   /* reset tries left */
    send_reset(a, 0);
    a->deadline_us = 0;   /* armed on the first tick, which knows the time */
}

void ambe_start_net(struct ambe *a, int fd)
{
    a->fd = fd;
    a->rx_len = 0;
    a->inflight = 0;
    a->channels = 1;
    a->product[0] = a->version[0] = 0;
    a->frames_in = a->frames_out = a->errors = 0;
    a->net = 1;
    a->state = AMBE_RESETTING;
    a->step = RESETS;
    send_reset(a, 0);
    a->deadline_us = 0;
}

void ambe_stop(struct ambe *a)
{
    a->fd = -1;
    a->inflight = 0;
    set_state(a, AMBE_CLOSED, "stopped");
}

/* a control answer; returns 0 if every status in it was success */
static int control_answer(struct ambe *a, const unsigned char *f, int n)
{
    int i = 0, bad = 0, ready = 0;
    while (i < n) {
        unsigned char id = f[i++];
        if (id >= F_CHANNEL0 && id < F_CHANNEL0 + AMBE_MAX_CH) continue;
        switch (id) {
        case F_READY: ready = 1; break;
        case F_PARITY: i++; break;
        case F_PRODID:
        case F_VERSTRING: {
            char *dst = id == F_PRODID ? a->product : a->version;
            size_t cap = id == F_PRODID ? sizeof a->product : sizeof a->version;
            size_t k = 0;
            while (i < n && f[i]) { if (k + 1 < cap) dst[k++] = (char)f[i]; i++; }
            dst[k] = 0;
            i++;   /* the NUL */
            break;
        }
        case F_RATET: case F_RATEP: case F_INIT: case F_ECMODE: case F_DCMODE: case F_RESET:
            if (i < n && f[i] != 0) bad = 1;
            i++;
            break;
        default:
            return bad ? -1 : (ready ? 1 : 0);   /* unknown: stop reading, keep what we have */
        }
    }
    if (bad) return -1;
    return ready ? 1 : 0;
}

static void packet(struct ambe *a, const unsigned char *p, int len, long long now)
{
    int type = p[3];
    const unsigned char *f = p + 4;
    int n = len - 4, ch = -1;
    /* parity, when present, is the last two bytes */
    if (n >= 2 && f[n - 2] == F_PARITY) {
        unsigned char x = 0;
        for (int i = 1; i < len - 1; i++) x ^= p[i];
        if (x != p[len - 1]) { a->errors++; return; }
        n -= 2;
    }
    if (type == T_CONTROL) {
        int r = control_answer(a, f, n);
        if (a->state == AMBE_RESETTING) {
            if (r == 1) {
                a->state = AMBE_CONFIG;
                a->step = 0;
                configure(a, now);
                if (a->on_state) a->on_state(a->ctx, AMBE_CONFIG, "reset");
            }
            return;
        }
        if (a->state == AMBE_CONFIG) {
            if (r < 0) { set_state(a, AMBE_FAILED, "configuration refused"); return; }
            if (a->step == 0) {
                a->channels = strstr(a->product, "3003") ? 3 : 1;
                a->step = 1;
                configure(a, now);
            } else {
                a->deadline_us = 0;
                set_state(a, AMBE_READY, a->product);
            }
            return;
        }
        if (a->inflight > 0) { a->inflight--; a->sent_at = now; }   /* a keepalive's answer */
        return;
    }
    if (n > 0 && f[0] >= F_CHANNEL0 && f[0] < F_CHANNEL0 + AMBE_MAX_CH) { ch = f[0] - F_CHANNEL0; f++; n--; }
    if (a->inflight > 0) a->inflight--;
    a->sent_at = now;
    if (type == T_SPEECH && n >= 2 && f[0] == F_SPCHD) {
        int ns = f[1];
        if (2 + ns * 2 > n) { a->errors++; return; }
        int16_t pcm[256];
        for (int i = 0; i < ns; i++) pcm[i] = (int16_t)((f[2 + 2 * i] << 8) | f[3 + 2 * i]);
        a->frames_out++;
        if (a->on_pcm) a->on_pcm(a->ctx, ch < 0 ? 0 : ch, pcm, ns);
    } else if (type == T_CHANNEL && n >= 2 && f[0] == F_CHAND) {
        int nbits = f[1], nb = (nbits + 7) / 8;
        if (2 + nb > n || nb != AMBE_BYTES) { a->errors++; return; }
        a->frames_out++;
        if (a->on_bits) a->on_bits(a->ctx, ch < 0 ? 0 : ch, f + 2);
    } else {
        a->errors++;
    }
}

int ambe_read(struct ambe *a, long long now)
{
    if (a->fd < 0) return -1;
    ssize_t r = read(a->fd, a->rx + a->rx_len, sizeof a->rx - (size_t)a->rx_len);
    if (r == 0 && a->net) return 0;   /* an empty datagram */
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
        set_state(a, AMBE_FAILED, a->net ? "AMBEserver not there" : "port gone");
        return -1;
    }
    if (r < 0) return 0;
    a->rx_len += (int)r;
    for (;;) {
        int s = 0;
        while (s < a->rx_len && a->rx[s] != START) s++;
        if (s) { memmove(a->rx, a->rx + s, (size_t)(a->rx_len - s)); a->rx_len -= s; }
        if (a->rx_len < 4) break;
        int len = 4 + ((a->rx[1] << 8) | a->rx[2]);
        if (len > (int)sizeof a->rx) {   /* nonsense: skip this start byte */
            memmove(a->rx, a->rx + 1, (size_t)(a->rx_len - 1));
            a->rx_len--;
            a->errors++;
            continue;
        }
        if (a->rx_len < len) break;
        packet(a, a->rx, len, now);
        memmove(a->rx, a->rx + len, (size_t)(a->rx_len - len));
        a->rx_len -= len;
    }
    return 0;
}

void ambe_tick(struct ambe *a, long long now)
{
    if (a->fd < 0) return;
    if (a->state == AMBE_RESETTING || a->state == AMBE_CONFIG) {
        if (!a->deadline_us) { a->deadline_us = now + CONTROL_MS * 1000LL; return; }
        if (now < a->deadline_us) return;
        if (a->state == AMBE_RESETTING && --a->step > 0) { send_reset(a, now); return; }
        set_state(a, AMBE_FAILED, a->state == AMBE_RESETTING ? "no answer to reset" : "no answer");
        return;
    }
    if (a->state == AMBE_READY && a->inflight > 0 && now - a->sent_at > DATA_MS * 1000LL) {
        a->inflight = 0;
        set_state(a, AMBE_FAILED, "stopped answering");
        return;
    }
    if (a->net && a->state == AMBE_READY && a->inflight == 0 && now - a->last_tx > KEEPALIVE_MS * 1000LL) {
        static const unsigned char f[] = {F_PRODID};
        unsigned char p[16];
        int n = ambe_pkt_control(p, f, sizeof f);
        if (put(a, p, n) < 0) { set_state(a, AMBE_FAILED, "write failed"); return; }
        a->inflight++;
        a->sent_at = now;
    }
}

static int data_ok(struct ambe *a, int ch, long long now)
{
    if (a->state != AMBE_READY || ch < 0 || ch >= a->channels) return 0;
    if (a->inflight == 0) a->sent_at = now;
    return 1;
}

static long long mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

int ambe_encode(struct ambe *a, int ch, const int16_t *pcm)
{
    unsigned char p[4 + 1 + 2 + AMBE_SAMPLES * 2 + 2];
    if (!data_ok(a, ch, mono_us())) return -1;
    int n = ambe_pkt_speech(p, a->channels > 1 ? ch : -1, pcm, AMBE_SAMPLES);
    if (put(a, p, n) < 0) { set_state(a, AMBE_FAILED, "write failed"); return -1; }
    a->inflight++;
    a->frames_in++;
    return 0;
}

int ambe_decode(struct ambe *a, int ch, const uint8_t *bits)
{
    unsigned char p[32];
    if (!data_ok(a, ch, mono_us())) return -1;
    int n = ambe_pkt_channel(p, a->channels > 1 ? ch : -1, bits, AMBE_BYTES * 8);
    if (put(a, p, n) < 0) { set_state(a, AMBE_FAILED, "write failed"); return -1; }
    a->inflight++;
    a->frames_in++;
    return 0;
}
