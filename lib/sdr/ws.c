/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ws: an RFC 6455 client for ws://, and wss:// on the phone. The frame decoder
 * is adapted from the SDK's share/t48/libt48/src/ws.c (also AGPL), which came
 * from M0LTE/esp32-knob-pages; the transport here is either plain TCP or
 * mbedTLS, so the same frames serve both sockets. The handshake is HTTP/1.1
 * Upgrade with a client key and version 13, Origin and User-Agent, and an
 * optional password in the query.
 *
 * Connection and upgrade block, up to a timeout. After that the socket is
 * non-blocking: ws_read parses what has arrived, and 0 means nothing complete.
 */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "sdr.h"

#ifdef UBER_TLS
/* HTTP's TLS, shared here rather than written twice. */
void *uber_tls_open(int fd, const char *host, int timeout_ms, char *err, size_t errn);
int uber_tls_send(void *t, const void *data, size_t len);
int uber_tls_recv(void *t, void *data, size_t len);
void uber_tls_close(void *t);
#endif

#define OP_CONT 0x0
#define OP_TEXT 0x1
#define OP_BINARY 0x2
#define OP_CLOSE 0x8
#define OP_PING 0x9
#define OP_PONG 0xA

#define CONNECT_MS 5000
#define TLS_MS 8000
#define IO_MS 8000
#define MAX_MSG (32 << 10)
#define HEAD_MAX 8192

struct uber_ws {
    int fd;
    int tls;
#ifdef UBER_TLS
    void *t;
#endif
    int closing;
    unsigned char *buf;         /* one message being reassembled, and a NUL */
    size_t cap, len;
    uint8_t msg_op;             /* 0 when no message is open */
    int overflow;
    uint8_t hdr[14];
    int hlen, hneed;
    uint8_t op;
    int fin, masked;
    uint8_t mask[4];
    uint64_t remain, pos;
    uint8_t ctrl[125];
    size_t clen;
    unsigned char pending[HEAD_MAX];    /* frames that came with the answer */
    size_t npending;
};

/* ---------- time, random and the transport ---------- */

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int wait_fd(int fd, short ev, long long deadline)
{
    for (;;) {
        long long left = deadline - now_ms();
        if (left <= 0) return -1;
        struct pollfd p = {fd, ev, 0};
        int r = poll(&p, 1, (int)left);
        if (r > 0) return 0;
        if (r < 0 && errno == EINTR) continue;
        return -1;
    }
}

static void random_bytes(unsigned char *p, size_t n)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    if (fd >= 0) {
        while (got < n) {
            ssize_t r = read(fd, p + got, n - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        close(fd);
    }
    if (got < n) {
        static unsigned long long seed;
        if (!seed) seed = (unsigned long long)now_ms() ^ (unsigned long long)getpid();
        for (; got < n; got++) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            p[got] = (unsigned char)(seed >> 33);
        }
    }
}

/* >0 bytes, 0 nothing yet, -1 gone. */
static int tr_read(uber_ws *ws, unsigned char *b, size_t n)
{
#ifdef UBER_TLS
    if (ws->tls) return uber_tls_recv(ws->t, b, n);
#endif
    ssize_t r = recv(ws->fd, b, n, MSG_DONTWAIT);
    if (r > 0) return (int)r;
    if (r == 0) return -1;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    return -1;
}

static int tr_write(uber_ws *ws, const void *data, size_t n)
{
#ifdef UBER_TLS
    if (ws->tls) return uber_tls_send(ws->t, data, n) == (int)n ? 0 : -1;
#endif
    const unsigned char *b = data;
    long long deadline = now_ms() + IO_MS;
    while (n) {
        ssize_t r = send(ws->fd, b, n, MSG_NOSIGNAL);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            if (wait_fd(ws->fd, POLLOUT, deadline) < 0) return -1;
            continue;
        }
        if (r <= 0) return -1;
        b += r;
        n -= (size_t)r;
    }
    return 0;
}

/* ---------- sending (a client's frames are always masked) ---------- */

static int send_frame(uber_ws *ws, int op, const void *payload, size_t len)
{
    unsigned char h[14], m[4], chunk[512];
    size_t hl = 2;
    random_bytes(m, sizeof m);
    h[0] = (unsigned char)(0x80 | (op & 0x0F));
    if (len < 126) {
        h[1] = (unsigned char)(0x80 | len);
    } else if (len < 65536) {
        h[1] = 0x80 | 126;
        h[2] = (unsigned char)(len >> 8);
        h[3] = (unsigned char)len;
        hl = 4;
    } else {
        h[1] = 0x80 | 127;
        for (int i = 0; i < 8; i++) h[2 + i] = (unsigned char)((uint64_t)len >> (56 - 8 * i));
        hl = 10;
    }
    memcpy(h + hl, m, 4);
    if (tr_write(ws, h, hl + 4)) return -1;
    const unsigned char *p = payload;
    for (size_t at = 0; at < len;) {
        size_t n = len - at < sizeof chunk ? len - at : sizeof chunk;
        for (size_t k = 0; k < n; k++) chunk[k] = p[at + k] ^ m[(at + k) & 3];
        if (tr_write(ws, chunk, n)) return -1;
        at += n;
    }
    return 0;
}

int ws_send_text(uber_ws *ws, const char *text, size_t len)
{
    return ws && !ws->closing ? send_frame(ws, OP_TEXT, text, len) : -1;
}

int ws_send_binary(uber_ws *ws, const void *data, size_t len)
{
    return ws && !ws->closing ? send_frame(ws, OP_BINARY, data, len) : -1;
}

/* ---------- receiving ---------- */

static void frame_done(uber_ws *ws, ws_cb cb, void *ctx, int *msgs)
{
    if (ws->op >= 0x8) {
        if (ws->op == OP_PING) {
            if (send_frame(ws, OP_PONG, ws->ctrl, ws->clen)) ws->closing = 1;
        } else if (ws->op == OP_CLOSE) {
            if (!ws->closing) {
                if (ws->clen >= 2) send_frame(ws, OP_CLOSE, ws->ctrl, 2);
                else send_frame(ws, OP_CLOSE, "\x03\xe8", 2);
            }
            ws->closing = 1;
        }
    } else if (ws->fin) {
        if (!ws->overflow && ws->msg_op) {
            ws->buf[ws->len] = 0;
            cb(ctx, ws->msg_op == OP_TEXT ? 0 : 1, ws->buf, ws->len);
            (*msgs)++;
        }
        ws->msg_op = 0;
        ws->len = 0;
        ws->overflow = 0;
    }
    ws->hlen = 0;
    ws->hneed = 2;
}

/* the header is complete: work out the payload. -1 on a protocol error */
static int header_done(uber_ws *ws)
{
    uint8_t b0 = ws->hdr[0], b1 = ws->hdr[1];
    uint64_t len = b1 & 0x7F;
    int i = 2;
    ws->fin = b0 & 0x80;
    ws->op = b0 & 0x0F;
    ws->masked = b1 & 0x80;
    if (len == 126) {
        len = (uint64_t)ws->hdr[2] << 8 | ws->hdr[3];
        i = 4;
    } else if (len == 127) {
        len = 0;
        for (int k = 0; k < 8; k++) len = len << 8 | ws->hdr[2 + k];
        i = 10;
    }
    if (ws->masked) memcpy(ws->mask, ws->hdr + i, 4);
    ws->remain = len;
    ws->pos = 0;
    if (ws->op >= 0x8) {
        if (!ws->fin || len > 125) return -1;
        ws->clen = 0;
    } else if (ws->op == OP_CONT) {
        if (!ws->msg_op) return -1;
    } else if (ws->op == OP_TEXT || ws->op == OP_BINARY) {
        if (ws->msg_op) return -1;
        ws->msg_op = ws->op;
        ws->len = 0;
        ws->overflow = 0;
    } else {
        return -1;
    }
    return 0;
}

static int feed(uber_ws *ws, const uint8_t *p, size_t n, ws_cb cb, void *ctx, int *msgs)
{
    size_t i = 0;
    while (i < n) {
        if (ws->hlen < ws->hneed) {
            ws->hdr[ws->hlen++] = p[i++];
            if (ws->hlen == 2) {
                uint8_t l = ws->hdr[1] & 0x7F;
                ws->hneed = 2 + (l == 126 ? 2 : l == 127 ? 8 : 0) + ((ws->hdr[1] & 0x80) ? 4 : 0);
            }
            if (ws->hlen == ws->hneed) {
                if (header_done(ws) < 0) return -1;
                if (ws->remain == 0) frame_done(ws, cb, ctx, msgs);
            }
            continue;
        }
        size_t take = n - i;
        if (take > ws->remain) take = (size_t)ws->remain;
        const uint8_t *src = p + i;
        if (ws->op >= 0x8) {
            for (size_t k = 0; k < take; k++)
                ws->ctrl[ws->clen++] = ws->masked ? src[k] ^ ws->mask[(ws->pos + k) & 3] : src[k];
        } else if (!ws->overflow) {
            if (ws->len + take > ws->cap) {
                ws->overflow = 1;
            } else {
                uint8_t *dst = ws->buf + ws->len;
                if (ws->masked)
                    for (size_t k = 0; k < take; k++) dst[k] = src[k] ^ ws->mask[(ws->pos + k) & 3];
                else
                    memcpy(dst, src, take);
                ws->len += take;
            }
        }
        ws->pos += take;
        ws->remain -= take;
        i += take;
        if (ws->remain == 0) frame_done(ws, cb, ctx, msgs);
    }
    return 0;
}

int ws_read(uber_ws *ws, ws_cb cb, void *ctx)
{
    unsigned char b[8192];
    int msgs = 0;
    if (!ws || ws->closing) return -1;
    if (ws->npending) {
        size_t n = ws->npending;
        ws->npending = 0;
        if (feed(ws, ws->pending, n, cb, ctx, &msgs) < 0) return -1;
        if (ws->closing) return -1;
    }
    for (int rounds = 0; rounds < 64; rounds++) {
        int k = tr_read(ws, b, sizeof b);
        if (k < 0) return -1;
        if (k == 0) break;
        if (feed(ws, b, (size_t)k, cb, ctx, &msgs) < 0) return -1;
        if (ws->closing) return -1;
    }
    return msgs;
}

/* ---------- the address, the query and the key ---------- */

static void url_encode(const char *s, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *s && o + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = 0;
}

static int is_default_port(const char *scheme, const char *port)
{
    return (!strcmp(scheme, "ws") && !strcmp(port, "80")) ||
           (!strcmp(scheme, "wss") && !strcmp(port, "443"));
}

static int parse_ws_url(const char *url, char *scheme, size_t sn, char *host, size_t hn,
                        char *port, size_t pn, char *path, size_t pathn)
{
    const char *p;
    if (!strncasecmp(url, "ws://", 5)) {
        snprintf(scheme, sn, "ws");
        snprintf(port, pn, "80");
        p = url + 5;
    } else if (!strncasecmp(url, "wss://", 6)) {
        snprintf(scheme, sn, "wss");
        snprintf(port, pn, "443");
        p = url + 6;
    } else {
        return -1;
    }
    size_t alen = strcspn(p, "/?#");
    char auth[300];
    if (alen == 0 || alen >= sizeof auth) return -1;
    memcpy(auth, p, alen);
    auth[alen] = 0;
    snprintf(path, pathn, "%s%s", p[alen] == '/' ? "" : "/", p + alen);
    char *hash = strchr(path, '#');
    if (hash) *hash = 0;
    char *colon = NULL;
    if (*auth == '[') {
        char *end = strchr(auth, ']');
        if (!end) return -1;
        *end = 0;
        snprintf(host, hn, "%s", auth + 1);
        if (end[1] == ':') colon = end + 2;
    } else {
        colon = strchr(auth, ':');
        if (colon) *colon++ = 0;
        snprintf(host, hn, "%s", auth);
    }
    if (!host[0]) return -1;
    if (colon && *colon) snprintf(port, pn, "%s", colon);
    return *port ? 0 : -1;
}

static void ws_key(const unsigned char rnd[16], char out[25])
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int o = 0;
    for (int i = 0; i < 16; i += 3) {
        uint32_t v = (uint32_t)rnd[i] << 16 |
                     (i + 1 < 16 ? (uint32_t)rnd[i + 1] << 8 : 0) |
                     (i + 2 < 16 ? rnd[i + 2] : 0);
        out[o++] = b64[(v >> 18) & 63];
        out[o++] = b64[(v >> 12) & 63];
        out[o++] = i + 1 < 16 ? b64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < 16 ? b64[v & 63] : '=';
    }
    out[o] = 0;
}

/* ---------- connecting ---------- */

static void tidy(char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 32 || (unsigned char)*s > 126) *s = '?';
}

uber_ws *ws_open(const char *url, const char *ua, const char *password, char *err, size_t errn)
{
    char scheme[8], host[128], port[8], path[768];
    unsigned char rnd[16], head[HEAD_MAX];
    char key[25], req[1280], origin[192];
    size_t got = 0, hl;
    char *end = NULL;
    uber_ws *ws = NULL;
    int fd = -1;

    if (!url || parse_ws_url(url, scheme, sizeof scheme, host, sizeof host,
                             port, sizeof port, path, sizeof path) < 0) {
        snprintf(err, errn, "Not a ws:// or wss:// address");
        return NULL;
    }
    if (password && *password && !strstr(path, "password=")) {
        char pw[256], sep = strchr(path, '?') ? '&' : '?';
        url_encode(password, pw, sizeof pw);
        size_t pl = strlen(path);
        snprintf(path + pl, sizeof path - pl, "%cpassword=%s", sep, pw);
    }

    struct addrinfo hints = {0}, *res = NULL, *ai;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) {
        snprintf(err, errn, "Unknown host");
        return NULL;
    }
    int last = ETIMEDOUT;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        int fl = fcntl(fd, F_GETFL);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int r = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            r = wait_fd(fd, POLLOUT, now_ms() + CONNECT_MS);
            int e = 0;
            socklen_t el = sizeof e;
            if (r == 0 && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) < 0 || e)) {
                r = -1;
                errno = e ? e : ECONNREFUSED;
            } else if (r < 0) {
                errno = ETIMEDOUT;
            }
        } else if (r < 0) {
            last = errno;
            close(fd);
            fd = -1;
            continue;
        }
        if (r == 0) {
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            break;
        }
        last = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        if (last == ECONNREFUSED) snprintf(err, errn, "Refused");
        else if (last == ETIMEDOUT) snprintf(err, errn, "No answer");
        else if (last == ENETUNREACH || last == EHOSTUNREACH) snprintf(err, errn, "No way there");
        else snprintf(err, errn, "Cannot connect (%s)", strerror(last));
        return NULL;
    }

    ws = calloc(1, sizeof *ws);
    if (!ws) {
        close(fd);
        snprintf(err, errn, "Out of memory");
        return NULL;
    }
    ws->fd = fd;
    if (!strcmp(scheme, "wss")) {
#ifdef UBER_TLS
        ws->t = uber_tls_open(fd, host, TLS_MS, err, errn);
        if (!ws->t) {
            ws_close(ws);
            return NULL;
        }
        ws->tls = 1;
#else
        close(fd);
        free(ws);
        snprintf(err, errn, "TLS is only on the phone");
        return NULL;
#endif
    }

    random_bytes(rnd, sizeof rnd);
    ws_key(rnd, key);
    int def = is_default_port(scheme, port);
    snprintf(origin, sizeof origin, "%s://%s%s%s", !strcmp(scheme, "wss") ? "https" : "http",
             strchr(host, ':') ? "[" : "", host, strchr(host, ':') ? "]" : "");
    size_t ol = strlen(origin);
    if (!def) snprintf(origin + ol, sizeof origin - ol, ":%s", port);
    snprintf(req, sizeof req,
             "GET %s HTTP/1.1\r\nHost: %s%s%s%s%s\r\nUser-Agent: %s\r\n"
             "Upgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nOrigin: %s\r\n\r\n",
             path, strchr(host, ':') ? "[" : "", host, strchr(host, ':') ? "]" : "",
             def ? "" : ":", def ? "" : port,
             ua && *ua ? ua : UBER_UA, key, origin);
    if (tr_write(ws, req, strlen(req)) < 0) {
        snprintf(err, errn, "Cannot send the upgrade");
        ws_close(ws);
        return NULL;
    }

    long long deadline = now_ms() + IO_MS;
    while (!end && got < sizeof head - 1) {
        int k = tr_read(ws, head + got, sizeof head - 1 - got);
        if (k < 0) break;
        if (k == 0) {
            if (wait_fd(fd, POLLIN, deadline) < 0) break;
            continue;
        }
        got += (size_t)k;
        head[got] = 0;
        end = strstr((char *)head, "\r\n\r\n");
    }
    if (got) head[got] = 0;
    if (!end || (strncmp((char *)head, "HTTP/1.1 101", 12) && strncmp((char *)head, "HTTP/1.0 101", 12))) {
        if (!got) {
            snprintf(err, errn, "No answer to the upgrade");
        } else {
            char line[80];
            size_t n = strcspn((char *)head, "\r\n");
            if (n >= sizeof line) n = sizeof line - 1;
            memcpy(line, head, n);
            line[n] = 0;
            tidy(line);
            snprintf(err, errn, "Refused: %s", line);
        }
        ws_close(ws);
        return NULL;
    }

    ws->buf = malloc(MAX_MSG + 1);
    if (!ws->buf) {
        snprintf(err, errn, "Out of memory");
        ws_close(ws);
        return NULL;
    }
    ws->cap = MAX_MSG;
    ws->hneed = 2;
    hl = (size_t)((end + 4) - (char *)head);
    /* what came with the answer is already the first frames */
    if (got > hl) {
        size_t n = got - hl;
        if (n > sizeof ws->pending) n = sizeof ws->pending;
        memcpy(ws->pending, head + hl, n);
        ws->npending = n;
    }
    return ws;
}

int ws_fd(const uber_ws *ws)
{
    return ws ? ws->fd : -1;
}

void ws_close(uber_ws *ws)
{
    if (!ws) return;
    if (!ws->closing && ws->buf) {
        send_frame(ws, OP_CLOSE, "\x03\xe8", 2);   /* 1000: normal */
        ws->closing = 1;
    }
#ifdef UBER_TLS
    if (ws->t) uber_tls_close(ws->t);
#endif
    if (ws->fd >= 0) close(ws->fd);
    ws->fd = -1;
    free(ws->buf);
    free(ws);
}
