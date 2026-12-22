// SPDX-License-Identifier: AGPL-3.0-or-later
/* rtsp: an RTSP client for one H.264 stream (RFC 2326 for the requests, RFC
 * 6184 for H.264 in RTP). Only what cameras need: TCP with the RTP packets
 * interleaved in the same connection, so nothing is lost and no firewall is
 * in the way; the video track only (a camera's audio is not asked for);
 * single NAL units, STAP-A and FU-A. */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "fetch.h"
#include "rtsp.h"

#define AU_MAX (2 << 20)   /* a picture bigger than this is refused */
#define PAD 64             /* zeroed room after a picture, as FFmpeg wants */
#define CONNECT_MS 4000
#define IO_SECONDS 6

struct rtsp {
    char host[128], port[8], url[512], base[512], control[512];
    char user[96], pass[160], where[200];
    int fd;
    pthread_mutex_t mu;
    unsigned char in[16384];
    size_t in_pos, in_have;
    int cseq;
    char session[128];
    int timeout_s;
    long long kept;            /* when the session was last kept alive */
    int auth;                  /* 0 none yet, 'B', 'D' */
    char realm[128], nonce[200], opaque[200], algorithm[24];
    int qop_auth;
    unsigned nc;
    int pt;                    /* the H.264 payload type in the SDP */
    uint8_t params[512];       /* SPS and PPS from the SDP, Annex B */
    size_t nparams;
    uint8_t *au, *out;         /* the picture being put together, and the one handed out */
    size_t au_len, out_len;
    uint32_t au_ts;
    int in_fu;                 /* inside a fragmented NAL unit */
    uint8_t pkt[65536];
};

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void unescape(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = {s[1], s[2], 0};
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

rtsp *rtsp_new(const char *url)
{
    rtsp *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->fd = -1;
    pthread_mutex_init(&r->mu, NULL);
    r->au = malloc(AU_MAX + PAD);
    r->out = malloc(AU_MAX + PAD);
    if (!r->au || !r->out) return NULL;
    if (strncmp(url, "rtsp://", 7)) return r;   /* host stays empty: rtsp_start says so */
    const char *p = url + 7;
    size_t alen = strcspn(p, "/?#");
    char auth[400];
    if (alen >= sizeof auth) return r;
    memcpy(auth, p, alen);
    auth[alen] = 0;
    char *hp = auth, *at = strrchr(auth, '@');
    if (at) {
        *at = 0;
        char *colon = strchr(auth, ':');
        if (colon) { *colon = 0; snprintf(r->pass, sizeof r->pass, "%s", colon + 1); unescape(r->pass); }
        snprintf(r->user, sizeof r->user, "%s", auth);
        unescape(r->user);
        hp = at + 1;
    }
    strcpy(r->port, "554");
    char *port = NULL;
    if (*hp == '[') {
        char *end = strchr(hp, ']');
        if (!end) return r;
        *end = 0;
        snprintf(r->host, sizeof r->host, "%s", hp + 1);
        if (end[1] == ':') port = end + 2;
    } else {
        port = strchr(hp, ':');
        if (port) *port++ = 0;
        snprintf(r->host, sizeof r->host, "%s", hp);
    }
    if (port && *port) snprintf(r->port, sizeof r->port, "%s", port);
    /* the address the requests name: as given, without the login */
    int lit = strchr(r->host, ':') != NULL;
    snprintf(r->url, sizeof r->url, "rtsp://%s%s%s:%s%s", lit ? "[" : "", r->host, lit ? "]" : "", r->port, p + alen);
    snprintf(r->where, sizeof r->where, "rtsp://%s:%s", r->host, r->port);
    return r;
}

void rtsp_free(rtsp *r)
{
    if (!r) return;
    rtsp_stop(r);
    pthread_mutex_destroy(&r->mu);
    free(r->au);
    free(r->out);
    free(r);
}

const char *rtsp_where(const rtsp *r) { return r->where[0] ? r->where : "(no address)"; }

const uint8_t *rtsp_params(const rtsp *r, size_t *len)
{
    *len = r->nparams;
    return r->params;
}

/* ---------- the connection ---------- */

static void set_fd(rtsp *r, int fd)
{
    pthread_mutex_lock(&r->mu);
    r->fd = fd;
    pthread_mutex_unlock(&r->mu);
}

void rtsp_abort(rtsp *r)
{
    pthread_mutex_lock(&r->mu);
    if (r->fd >= 0) shutdown(r->fd, SHUT_RDWR);
    pthread_mutex_unlock(&r->mu);
}

static void close_fd(rtsp *r)
{
    if (r->fd >= 0) {
        int fd = r->fd;
        set_fd(r, -1);
        close(fd);
    }
    r->in_pos = r->in_have = 0;
}

static int tcp_connect(rtsp *r, char *err, size_t errn)
{
    struct addrinfo hints = {0}, *res, *ai;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(r->host, r->port, &hints, &res) != 0 || !res) { snprintf(err, errn, "Unknown host"); return -1; }
    int fd = -1, last = ETIMEDOUT;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) { last = errno; continue; }
        set_fd(r, fd);
        int fl = fcntl(fd, F_GETFL);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int c = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (c < 0 && errno == EINPROGRESS) {
            struct pollfd p = {fd, POLLOUT, 0};
            c = poll(&p, 1, CONNECT_MS) == 1 ? 0 : -1;
            int e = 0;
            socklen_t el = sizeof e;
            if (c == 0 && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) < 0 || e)) { c = -1; errno = e; }
            else if (c < 0) errno = ETIMEDOUT;
        }
        if (c == 0) {
            fcntl(fd, F_SETFL, fl);
            struct timeval tv = {IO_SECONDS, 0};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            break;
        }
        last = errno;
        set_fd(r, -1);
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        if (last == ECONNREFUSED) snprintf(err, errn, "Stream refused");
        else if (last == ETIMEDOUT) snprintf(err, errn, "Stream: no answer");
        else snprintf(err, errn, "Stream: cannot connect (%s)", strerror(last));
        return -1;
    }
    return 0;
}

static int fill(rtsp *r)
{
    ssize_t n = recv(r->fd, r->in, sizeof r->in, 0);
    r->in_pos = 0;
    r->in_have = n > 0 ? (size_t)n : 0;
    return n > 0 ? 1 : n == 0 ? 0 : -1;
}

static int get_byte(rtsp *r)
{
    if (r->in_pos == r->in_have && fill(r) <= 0) return -1;
    return r->in[r->in_pos++];
}

static int get_n(rtsp *r, uint8_t *b, size_t n)
{
    while (n) {
        if (r->in_pos == r->in_have && fill(r) <= 0) return -1;
        size_t k = r->in_have - r->in_pos;
        if (k > n) k = n;
        if (b) memcpy(b, r->in + r->in_pos, k), b += k;
        r->in_pos += k;
        n -= k;
    }
    return 0;
}

static int read_line(rtsp *r, char *line, size_t max)
{
    size_t n = 0;
    for (;;) {
        int c = get_byte(r);
        if (c < 0) return -1;
        if (c == '\n') break;
        if (n + 1 < max) line[n++] = (char)c;
    }
    if (n && line[n - 1] == '\r') n--;
    line[n] = 0;
    return (int)n;
}

static int send_all(rtsp *r, const char *b, size_t n)
{
    while (n) {
        ssize_t k = send(r->fd, b, n, MSG_NOSIGNAL);
        if (k <= 0) return -1;
        b += k;
        n -= (size_t)k;
    }
    return 0;
}

/* ---------- requests ---------- */

static void auth_line(rtsp *r, const char *method, const char *uri, char *out, size_t outn)
{
    out[0] = 0;
    if (!r->user[0] || !r->auth) return;
    if (r->auth == 'B') {
        char up[300], b[420];
        snprintf(up, sizeof up, "%s:%s", r->user, r->pass);
        login_base64(up, b, sizeof b);
        snprintf(out, outn, "Authorization: Basic %s\r\n", b);
        return;
    }
    char a1[600], ha1[33], a2[700], ha2[33], resp[33], cnonce[17], all[1600];
    snprintf(a1, sizeof a1, "%s:%s:%s", r->user, r->realm, r->pass);
    login_md5_hex(a1, ha1);
    snprintf(a2, sizeof a2, "%s:%s", method, uri);
    login_md5_hex(a2, ha2);
    snprintf(cnonce, sizeof cnonce, "%08lx%08lx", (unsigned long)random(), (unsigned long)time(NULL));
    r->nc++;
    if (r->qop_auth) snprintf(all, sizeof all, "%s:%s:%08x:%s:auth:%s", ha1, r->nonce, r->nc, cnonce, ha2);
    else snprintf(all, sizeof all, "%s:%s:%s", ha1, r->nonce, ha2);
    login_md5_hex(all, resp);
    int n = snprintf(out, outn, "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\"",
                     r->user, r->realm, r->nonce, uri, resp);
    if (r->opaque[0] && n > 0 && (size_t)n < outn) n += snprintf(out + n, outn - n, ", opaque=\"%s\"", r->opaque);
    if (r->qop_auth && n > 0 && (size_t)n < outn) n += snprintf(out + n, outn - n, ", qop=auth, nc=%08x, cnonce=\"%s\"", r->nc, cnonce);
    if (n > 0 && (size_t)n < outn) snprintf(out + n, outn - n, "\r\n");
}

static int take_challenge(rtsp *r, const char *v)
{
    if (!strncasecmp(v, "Digest", 6)) {
        char qop[64];
        login_param(v, "realm", r->realm, sizeof r->realm);
        login_param(v, "nonce", r->nonce, sizeof r->nonce);
        login_param(v, "opaque", r->opaque, sizeof r->opaque);
        login_param(v, "algorithm", r->algorithm, sizeof r->algorithm);
        login_param(v, "qop", qop, sizeof qop);
        r->qop_auth = strstr(qop, "auth") != NULL;
        r->nc = 0;
        r->auth = 'D';
        return 1;
    }
    if (!strncasecmp(v, "Basic", 5) && r->auth != 'D') { r->auth = 'B'; return 1; }
    return 0;
}

/* the rest of an answer whose first byte has been read: its status, the
 * headers we want, and its body; skipping any RTP packets in the way */
static int read_answer(rtsp *r, int first, char *body, size_t bodyn, int *challenged, char *err, size_t errn)
{
    char line[1024];
    int c = first;
    while (c == '$') {   /* an interleaved packet that came before the answer */
        uint8_t h[3];
        if (get_n(r, h, 3) < 0) goto cut;
        if (get_n(r, NULL, (size_t)(h[1] << 8 | h[2])) < 0) goto cut;
        if ((c = get_byte(r)) < 0) goto cut;
    }
    line[0] = (char)c;
    if (read_line(r, line + 1, sizeof line - 1) < 0) goto cut;
    if (strncmp(line, "RTSP/1.0 ", 9)) { snprintf(err, errn, "Stream: not RTSP"); return -1; }
    int status = atoi(line + 9);
    long clen = 0;
    *challenged = 0;
    for (;;) {
        int n = read_line(r, line, sizeof line);
        if (n < 0) goto cut;
        if (!n) break;
        char *v = strchr(line, ':');
        if (!v) continue;
        *v++ = 0;
        while (*v == ' ') v++;
        if (!strcasecmp(line, "Content-Length")) clen = atol(v);
        else if (!strcasecmp(line, "WWW-Authenticate") && status == 401) *challenged |= take_challenge(r, v);
        else if (!strcasecmp(line, "Content-Base") || (!strcasecmp(line, "Content-Location") && !r->base[0]))
            snprintf(r->base, sizeof r->base, "%s", v);
        else if (!strcasecmp(line, "Session")) {
            char *semi = strchr(v, ';');
            if (semi) {
                char *t = strstr(semi, "timeout=");
                if (t) r->timeout_s = atoi(t + 8);
                *semi = 0;
            }
            snprintf(r->session, sizeof r->session, "%s", v);
        }
    }
    if (clen < 0 || clen > 65535) { snprintf(err, errn, "Stream: answer too big"); return -1; }
    if (body && bodyn) {
        size_t keep = (size_t)clen < bodyn ? (size_t)clen : bodyn - 1;
        if (get_n(r, (uint8_t *)body, keep) < 0 || get_n(r, NULL, clen - keep) < 0) goto cut;
        body[keep] = 0;
    } else if (get_n(r, NULL, clen) < 0) goto cut;
    return status;
cut:
    snprintf(err, errn, "Stream cut off");
    return -1;
}

static int send_request(rtsp *r, const char *method, const char *uri, const char *extra)
{
    char req[3000], auth[1800];
    auth_line(r, method, uri, auth, sizeof auth);
    snprintf(req, sizeof req, "%s %s RTSP/1.0\r\nCSeq: %d\r\nUser-Agent: t48-cameras\r\n%s%s%s%s%s\r\n", method, uri, ++r->cseq,
             r->session[0] ? "Session: " : "", r->session, r->session[0] ? "\r\n" : "", auth, extra ? extra : "");
    return send_all(r, req, strlen(req));
}

/* a request and its answer, answering a login once: the status, or -1 */
static int request(rtsp *r, const char *method, const char *uri, const char *extra, char *body, size_t bodyn, char *err, size_t errn)
{
    for (int tries = 0; tries < 2; tries++) {
        int challenged;
        if (send_request(r, method, uri, extra) < 0) { snprintf(err, errn, "Stream cut off"); return -1; }
        int c = get_byte(r);
        if (c < 0) { snprintf(err, errn, "Stream: no answer"); return -1; }
        int st = read_answer(r, c, body, bodyn, &challenged, err, errn);
        if (st == 401 && challenged && r->user[0] && tries == 0) continue;
        return st;
    }
    return 401;
}

/* ---------- the description ---------- */

static size_t unbase64(const char *in, size_t n, uint8_t *out, size_t outn)
{
    size_t o = 0;
    unsigned v = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)in[i], d;
        if (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '+') d = 62;
        else if (c == '/') d = 63;
        else continue;
        v = v << 6 | d;
        bits += 6;
        if (bits >= 8 && o < outn) {
            bits -= 8;
            out[o++] = (uint8_t)(v >> bits);
        }
    }
    return o;
}

/* the video track: its control address, payload type, SPS and PPS */
static int read_sdp(rtsp *r, char *sdp, char *err, size_t errn)
{
    int video = 0, found = 0;
    char control[512] = "";
    r->pt = -1;
    for (char *line = strtok(sdp, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        if (!strncmp(line, "m=", 2)) {
            if (found) break;   /* the first video track only */
            video = !strncmp(line, "m=video", 7);
            if (video) found = 1;
            continue;
        }
        if (!video) continue;
        if (!strncmp(line, "a=control:", 10)) snprintf(control, sizeof control, "%s", line + 10);
        else if (!strncmp(line, "a=rtpmap:", 9)) {
            if (strcasestr(line, "H264/")) r->pt = atoi(line + 9);
            else if (strcasestr(line, "H265/") || strcasestr(line, "HEVC/")) { snprintf(err, errn, "Stream is H.265, not H.264"); return -1; }
        } else if (!strncmp(line, "a=fmtp:", 7)) {
            char *sp = strstr(line, "sprop-parameter-sets=");
            if (!sp) continue;
            sp += 21;
            r->nparams = 0;
            while (*sp && *sp != ';' && *sp != ' ') {
                size_t n = strcspn(sp, ",; ");
                if (r->nparams + 4 + n < sizeof r->params) {
                    memcpy(r->params + r->nparams, "\0\0\0\1", 4);
                    r->nparams += 4;
                    r->nparams += unbase64(sp, n, r->params + r->nparams, sizeof r->params - r->nparams);
                }
                sp += n;
                if (*sp == ',') sp++;
            }
        }
    }
    if (!found) { snprintf(err, errn, "Stream has no video"); return -1; }
    if (r->pt < 0) { snprintf(err, errn, "Stream is not H.264"); return -1; }
    const char *base = r->base[0] ? r->base : r->url;
    if (!control[0] || !strcmp(control, "*")) snprintf(r->control, sizeof r->control, "%s", base);
    else if (!strncasecmp(control, "rtsp://", 7)) snprintf(r->control, sizeof r->control, "%s", control);
    else {
        size_t bl = strlen(base);
        snprintf(r->control, sizeof r->control, "%s%s%s", base, bl && base[bl - 1] == '/' ? "" : "/", control);
    }
    return 0;
}

int rtsp_start(rtsp *r, char *err, size_t errn)
{
    char sdp[8192];
    if (!r->host[0]) { snprintf(err, errn, "Not an rtsp:// address"); return -1; }
    rtsp_stop(r);
    r->session[0] = r->base[0] = 0;
    r->timeout_s = 60;
    r->au_len = 0;
    r->in_fu = 0;
    if (tcp_connect(r, err, errn) < 0) return -1;
    int st = request(r, "DESCRIBE", r->url, "Accept: application/sdp\r\n", sdp, sizeof sdp, err, errn);
    if (st != 200) goto failed;
    if (read_sdp(r, sdp, err, errn) < 0) { close_fd(r); return -1; }
    st = request(r, "SETUP", r->control, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n", NULL, 0, err, errn);
    if (st != 200) goto failed;
    if (!r->session[0]) { snprintf(err, errn, "Stream: no session"); close_fd(r); return -1; }
    st = request(r, "PLAY", r->base[0] ? r->base : r->url, "Range: npt=0.000-\r\n", NULL, 0, err, errn);
    if (st != 200) goto failed;
    r->kept = now_ms();
    return 0;
failed:
    if (st == 401 || st == 403) snprintf(err, errn, "Stream: login refused");
    else if (st == 404) snprintf(err, errn, "Stream: not found (RTSP 404)");
    else if (st > 0) snprintf(err, errn, "Stream: RTSP %d", st);
    close_fd(r);
    return -1;
}

void rtsp_stop(rtsp *r)
{
    if (r->fd < 0) return;
    if (r->session[0]) send_request(r, "TEARDOWN", r->base[0] ? r->base : r->url, NULL);
    close_fd(r);
    r->session[0] = 0;
}

/* ---------- the pictures ---------- */

static void add_nal(rtsp *r, const uint8_t *p, size_t n, int start_code)
{
    if (r->au_len + 4 + n > AU_MAX) return;   /* too big: dropped, and the decoder copes */
    if (start_code) {
        memcpy(r->au + r->au_len, "\0\0\0\1", 4);
        r->au_len += 4;
    }
    memcpy(r->au + r->au_len, p, n);
    r->au_len += n;
}

/* the picture put together so far becomes the one handed out */
static void finish(rtsp *r)
{
    uint8_t *t = r->out;
    r->out = r->au;
    r->out_len = r->au_len;
    r->au = t;
    r->au_len = 0;
    r->in_fu = 0;
    memset(r->out + r->out_len, 0, PAD);
}

/* one RTP packet: 1 if it finished a picture */
static int rtp(rtsp *r, const uint8_t *b, size_t n)
{
    if (n < 12 || (b[0] >> 6) != 2) return 0;
    size_t off = 12 + 4 * (b[0] & 0x0F);
    if (b[0] & 0x10) {   /* a header extension */
        if (n < off + 4) return 0;
        off += 4 + 4 * (size_t)(b[off + 2] << 8 | b[off + 3]);
    }
    if (b[0] & 0x20 && n > off) n -= b[n - 1];   /* padding */
    if ((b[1] & 0x7F) != r->pt || n <= off) return 0;
    int marker = b[1] & 0x80, done = 0;
    uint32_t ts = (uint32_t)b[4] << 24 | b[5] << 16 | b[6] << 8 | b[7];
    if (r->au_len && ts != r->au_ts) { finish(r); done = 1; }   /* a camera that does not mark the last packet */
    r->au_ts = ts;
    const uint8_t *p = b + off;
    size_t len = n - off;
    int type = p[0] & 0x1F;
    if (type >= 1 && type <= 23) add_nal(r, p, len, 1);
    else if (type == 24) {   /* STAP-A: several small ones */
        size_t i = 1;
        while (i + 2 <= len) {
            size_t sz = (size_t)(p[i] << 8 | p[i + 1]);
            i += 2;
            if (i + sz > len) break;
            add_nal(r, p + i, sz, 1);
            i += sz;
        }
    } else if (type == 28 && len > 2) {   /* FU-A: one in pieces */
        if (p[1] & 0x80) {
            uint8_t h = (p[0] & 0xE0) | (p[1] & 0x1F);
            add_nal(r, &h, 1, 1);
            r->in_fu = 1;
        }
        if (r->in_fu) add_nal(r, p + 2, len - 2, 0);
        if (p[1] & 0x40) r->in_fu = 0;
    }
    if (marker && r->au_len && !done) { finish(r); done = 1; }
    return done;
}

int rtsp_next(rtsp *r, const uint8_t **au, size_t *len, char *err, size_t errn)
{
    for (;;) {
        /* keep the session alive: cameras end it after its timeout without a request */
        int keep = r->timeout_s > 10 ? r->timeout_s / 2 : 5;
        if (now_ms() - r->kept > keep * 1000LL) {
            r->kept = now_ms();
            if (send_request(r, "GET_PARAMETER", r->base[0] ? r->base : r->url, NULL) < 0) { snprintf(err, errn, "Stream cut off"); return -1; }
        }
        int c = get_byte(r);
        if (c < 0) { snprintf(err, errn, "Stream stopped"); return -1; }
        if (c == '$') {
            uint8_t h[3];
            if (get_n(r, h, 3) < 0) { snprintf(err, errn, "Stream cut off"); return -1; }
            size_t n = (size_t)(h[1] << 8 | h[2]);
            if (get_n(r, r->pkt, n) < 0) { snprintf(err, errn, "Stream cut off"); return -1; }
            if (h[0] == 0 && rtp(r, r->pkt, n)) {
                *au = r->out;
                *len = r->out_len;
                return 0;
            }
        } else if (c == 'R') {   /* the answer to a keep-alive */
            int ch;
            if (read_answer(r, c, NULL, 0, &ch, err, errn) < 0) return -1;
        }
        /* anything else: skip a byte until the stream lines up again */
    }
}
