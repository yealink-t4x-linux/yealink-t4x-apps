// SPDX-License-Identifier: AGPL-3.0-or-later
/* radiohead.codec2: Codec2 3200 in software, as a codec module of the RadioHead app
 * (../radiohead/MODULES.md). RadioHead starts this program with a SEQPACKET socket
 * on RADIO_MODULE_FD: JSON messages to agree what is wanted, then one frame
 * to a message, each answered in order. It ends when RadioHead closes the socket.
 * A small example of the protocol as much as anything: another codec module
 * would differ only in its codec. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include "codec2.h"
#include "t48.h"

#define PROTOCOL 1
#define CODEC "codec2-3200"
#define CHANNELS 8
#define SAMPLES 160
#define BYTES 8

static int fd;
static struct CODEC2 *ch[CHANNELS];

static void say(const char *s)
{
    if (send(fd, s, strlen(s), MSG_NOSIGNAL) < 0) exit(0);
}

static void answer(const char *type, int c, const char *code, const char *text)
{
    char b[256];
    if (code) snprintf(b, sizeof b, "{\"type\":\"%s\",\"channel\":%d,\"code\":\"%s\",\"text\":\"%s\"}", type, c, code, text);
    else snprintf(b, sizeof b, "{\"type\":\"%s\",\"channel\":%d}", type, c);
    say(b);
}

static void on_json(const char *b, size_t n)
{
    const char *e = b + n;
    char type[16] = "", codec[32] = "";
    double d = -1;
    t48_json_str(t48_json_get(b, e, "type"), e, type, sizeof type);
    if (!t48_json_num(t48_json_get(b, e, "channel"), e, &d) || d < 0 || d >= CHANNELS || d != (int)d) return;
    int c = (int)d;
    if (!strcmp(type, "open")) {
        t48_json_str(t48_json_get(b, e, "codec"), e, codec, sizeof codec);
        if (strcmp(codec, CODEC)) { answer("nak", c, "unsupported_codec", "Only codec2-3200"); return; }
        if (ch[c]) codec2_destroy(ch[c]);
        ch[c] = codec2_create(CODEC2_MODE_3200);
        if (!ch[c]) { answer("nak", c, "failed", "Out of memory"); return; }
        answer("ack", c, NULL, NULL);
    } else if (!strcmp(type, "reset")) {
        if (!ch[c]) { answer("nak", c, "not_open", "Not open"); return; }
        codec2_destroy(ch[c]);
        ch[c] = codec2_create(CODEC2_MODE_3200);
        answer(ch[c] ? "ack" : "nak", c, ch[c] ? NULL : "failed", "Out of memory");
    } else if (!strcmp(type, "close")) {
        if (ch[c]) codec2_destroy(ch[c]);
        ch[c] = NULL;
    }
    /* anything else: ignored, as the protocol asks */
}

/* a frame: kind, channel, sequence (two bytes, little-endian), then the data.
 * The answer carries the same channel and sequence. */
static void on_frame(const uint8_t *b, size_t n)
{
    uint8_t out[4 + SAMPLES * 2];
    int c = b[1];
    size_t len = 4;
    out[1] = b[1]; out[2] = b[2]; out[3] = b[3];
    if (b[0] == 0x01) {   /* encode: speech in, a frame out */
        out[0] = 0x81;
        if (c < CHANNELS && ch[c] && n == 4 + SAMPLES * 2) {
            int16_t pcm[SAMPLES];
            for (int i = 0; i < SAMPLES; i++) pcm[i] = (int16_t)(b[4 + 2 * i] | b[5 + 2 * i] << 8);
            codec2_encode(ch[c], out + 4, pcm);
            len += BYTES;
        }
    } else if (b[0] == 0x02) {   /* decode: a frame in, speech out */
        out[0] = 0x82;
        if (c < CHANNELS && ch[c] && n == 4 + BYTES) {
            int16_t pcm[SAMPLES];
            codec2_decode(ch[c], pcm, b + 4);
            for (int i = 0; i < SAMPLES; i++) { out[4 + 2 * i] = (uint8_t)(pcm[i] & 0xFF); out[5 + 2 * i] = (uint8_t)((uint16_t)pcm[i] >> 8); }
            len += SAMPLES * 2;
        }
    } else return;   /* a kind this version does not know */
    if (send(fd, out, len, MSG_NOSIGNAL) < 0) exit(0);
}

int main(void)
{
    const char *f = getenv("RADIO_MODULE_FD");
    fd = f ? atoi(f) : 3;
    char reg[256];
    snprintf(reg, sizeof reg, "{\"type\":\"register\",\"protocol\":%d,\"role\":\"codec\",\"name\":\"codec2\",\"version\":\"0.1.0\","
             "\"codecs\":[{\"codec\":\"%s\",\"encode\":true,\"decode\":true}]}", PROTOCOL, CODEC);
    say(reg);
    uint8_t b[4096];
    for (;;) {
        ssize_t n = recv(fd, b, sizeof b - 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;   /* RadioHead has closed it */
        if (b[0] == '{') { b[n] = 0; on_json((const char *)b, (size_t)n); }
        else if (n >= 4) on_frame(b, (size_t)n);
    }
}
