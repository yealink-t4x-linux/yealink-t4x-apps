// SPDX-License-Identifier: AGPL-3.0-or-later
/* fetch: one picture at a time from a camera's picture address, over HTTP/1.1
 * with the connection kept open between pictures (so 8 a second is not 8 TCP
 * and TLS handshakes a second), Basic or Digest login, and https:// through
 * the SDK's mbedTLS on the phone. The camera's certificate is not checked:
 * cameras on a home network have ones they made themselves. */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "fetch.h"

#ifdef CAM_TLS
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/version.h>
#if MBEDTLS_VERSION_MAJOR >= 3 && defined(MBEDTLS_PSA_CRYPTO_C)
#include <psa/crypto.h>
#endif
#endif

#define BODY_MAX (8 << 20)      /* a picture bigger than this is refused */
#define CONNECT_MS 4000
#define IO_SECONDS 6

struct fetcher {
    char scheme;                /* 'h' http, 's' https, 'f' file */
    char host[128], port[8], path[1024];
    char user[96], pass[160];
    char where[200];
    int fd;
    pthread_mutex_t mu;         /* fd, against fetch_abort from another thread */
    unsigned char *body;
    size_t cap;
    unsigned char in[16384];    /* what has been read and not yet used */
    size_t in_pos, in_have;
    int auth;                   /* 0 none yet, 'B' Basic, 'D' Digest */
    char realm[128], nonce[200], opaque[200], algorithm[24];
    int qop_auth;
    unsigned nc;
#ifdef CAM_TLS
    int tls_made, tls_on, have_session, save_session, tls12;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ssl_session session;
#endif
};

/* ---------- MD5 (RFC 1321), for Digest login ---------- */

typedef struct { uint32_t s[4]; uint64_t n; unsigned char b[64]; } md5_ctx;

#define ROL(x, c) (((x) << (c)) | ((x) >> (32 - (c))))
static void md5_block(md5_ctx *m, const unsigned char *p)
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const unsigned char R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
                                        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t w[16], a = m->s[0], b = m->s[1], c = m->s[2], d = m->s[3];
    for (int i = 0; i < 16; i++)
        w[i] = p[i * 4] | p[i * 4 + 1] << 8 | p[i * 4 + 2] << 16 | (uint32_t)p[i * 4 + 3] << 24;
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = (7 * i) & 15; }
        uint32_t t = d;
        d = c;
        c = b;
        b = b + ROL(a + f + K[i] + w[g], R[i]);
        a = t;
    }
    m->s[0] += a; m->s[1] += b; m->s[2] += c; m->s[3] += d;
}

void login_md5_hex(const char *str, char out[33])
{
    md5_ctx m = {{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476}, 0, {0}};
    size_t len = strlen(str), i = 0;
    for (; i + 64 <= len; i += 64) md5_block(&m, (const unsigned char *)str + i);
    unsigned char tail[128] = {0};
    size_t r = len - i;
    memcpy(tail, str + i, r);
    tail[r] = 0x80;
    size_t tl = r + 9 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int k = 0; k < 8; k++) tail[tl - 8 + k] = (unsigned char)(bits >> (8 * k));
    md5_block(&m, tail);
    if (tl == 128) md5_block(&m, tail + 64);
    for (int k = 0; k < 16; k++) sprintf(out + 2 * k, "%02x", (m.s[k / 4] >> (8 * (k % 4))) & 0xff);
}

void login_base64(const char *in, char *out, size_t outn)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t len = strlen(in), o = 0;
    for (size_t i = 0; i < len && o + 5 < outn; i += 3) {
        unsigned v = (unsigned char)in[i] << 16 | (i + 1 < len ? (unsigned char)in[i + 1] << 8 : 0) | (i + 2 < len ? (unsigned char)in[i + 2] : 0);
        out[o++] = T[v >> 18 & 63];
        out[o++] = T[v >> 12 & 63];
        out[o++] = i + 1 < len ? T[v >> 6 & 63] : '=';
        out[o++] = i + 2 < len ? T[v & 63] : '=';
    }
    out[o] = 0;
}

/* ---------- the address ---------- */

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

static int parse_url(fetcher *f, const char *url)
{
    const char *p;
    if (!strncmp(url, "http://", 7)) { f->scheme = 'h'; p = url + 7; strcpy(f->port, "80"); }
    else if (!strncmp(url, "https://", 8)) { f->scheme = 's'; p = url + 8; strcpy(f->port, "443"); }
    else if (!strncmp(url, "file://", 7)) {
        f->scheme = 'f';
        snprintf(f->path, sizeof f->path, "%s", url + 7);
        snprintf(f->where, sizeof f->where, "%s", url);
        return 0;
    } else return -1;
    size_t alen = strcspn(p, "/?#");
    char auth[400];
    if (alen >= sizeof auth) return -1;
    memcpy(auth, p, alen);
    auth[alen] = 0;
    snprintf(f->path, sizeof f->path, "%s%s", p[alen] == '/' ? "" : "/", p + alen);
    char *hash = strchr(f->path, '#');
    if (hash) *hash = 0;
    char *hp = auth, *at = strrchr(auth, '@');
    if (at) {
        *at = 0;
        char *colon = strchr(auth, ':');
        if (colon) { *colon = 0; snprintf(f->pass, sizeof f->pass, "%s", colon + 1); unescape(f->pass); }
        snprintf(f->user, sizeof f->user, "%s", auth);
        unescape(f->user);
        hp = at + 1;
    }
    char *port = NULL;
    if (*hp == '[') {
        char *end = strchr(hp, ']');
        if (!end) return -1;
        *end = 0;
        snprintf(f->host, sizeof f->host, "%s", hp + 1);
        if (end[1] == ':') port = end + 2;
    } else {
        port = strchr(hp, ':');
        if (port) *port++ = 0;
        snprintf(f->host, sizeof f->host, "%s", hp);
    }
    if (port && *port) snprintf(f->port, sizeof f->port, "%s", port);
    if (!f->host[0]) return -1;
    snprintf(f->where, sizeof f->where, "%s://%s:%s", f->scheme == 's' ? "https" : "http", f->host, f->port);
    return 0;
}

fetcher *fetch_new(const char *url)
{
    fetcher *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->fd = -1;
    pthread_mutex_init(&f->mu, NULL);
    if (parse_url(f, url) < 0) f->scheme = 0;
    return f;
}

const char *fetch_where(const fetcher *f) { return f->where[0] ? f->where : "(no address)"; }

/* ---------- the connection ---------- */

static void set_fd(fetcher *f, int fd)
{
    pthread_mutex_lock(&f->mu);
    f->fd = fd;
    pthread_mutex_unlock(&f->mu);
}

void fetch_abort(fetcher *f)
{
    pthread_mutex_lock(&f->mu);
    if (f->fd >= 0) shutdown(f->fd, SHUT_RDWR);
    pthread_mutex_unlock(&f->mu);
}

void fetch_close(fetcher *f)
{
#ifdef CAM_TLS
    if (f->tls_on) {
        mbedtls_ssl_close_notify(&f->ssl);
        mbedtls_ssl_session_reset(&f->ssl);
        f->tls_on = 0;
    }
#endif
    if (f->fd >= 0) {
        int fd = f->fd;
        set_fd(f, -1);
        close(fd);
    }
    f->in_pos = f->in_have = 0;
}

static int tcp_connect(fetcher *f, char *err, size_t errn)
{
    struct addrinfo hints = {0}, *res, *ai;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(f->host, f->port, &hints, &res) != 0 || !res) {
        snprintf(err, errn, "Unknown host");
        return -1;
    }
    int fd = -1, last = ETIMEDOUT;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        set_fd(f, fd);
        int fl = fcntl(fd, F_GETFL);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int r = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            struct pollfd p = {fd, POLLOUT, 0};
            r = poll(&p, 1, CONNECT_MS) == 1 ? 0 : -1;
            int e = 0;
            socklen_t el = sizeof e;
            if (r == 0 && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) < 0 || e)) { r = -1; errno = e; }
            else if (r < 0) errno = ETIMEDOUT;
        }
        if (r == 0) {
            fcntl(fd, F_SETFL, fl);
            struct timeval tv = {IO_SECONDS, 0};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            break;
        }
        last = errno;
        set_fd(f, -1);
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        if (last == ECONNREFUSED) snprintf(err, errn, "Refused");
        else if (last == ETIMEDOUT) snprintf(err, errn, "No answer");
        else if (last == ENETUNREACH || last == EHOSTUNREACH) snprintf(err, errn, "No way there");
        else snprintf(err, errn, "Cannot connect (%s)", strerror(last));
        return -1;
    }
    return 0;
}

#ifdef CAM_TLS
static int bio_send(void *ctx, const unsigned char *b, size_t n)
{
    fetcher *f = ctx;
    ssize_t r = send(f->fd, b, n, MSG_NOSIGNAL);
    return r < 0 ? MBEDTLS_ERR_NET_SEND_FAILED : (int)r;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n)
{
    fetcher *f = ctx;
    ssize_t r = recv(f->fd, b, n, 0);
    return r < 0 ? MBEDTLS_ERR_NET_RECV_FAILED : (int)r;
}

static int tls_start(fetcher *f, char *err, size_t errn)
{
    if (!f->tls_made) {
#if MBEDTLS_VERSION_MAJOR >= 3 && defined(MBEDTLS_PSA_CRYPTO_C)
        psa_crypto_init();
#endif
        mbedtls_ssl_init(&f->ssl);
        mbedtls_ssl_config_init(&f->conf);
        mbedtls_entropy_init(&f->entropy);
        mbedtls_ctr_drbg_init(&f->drbg);
        mbedtls_ssl_session_init(&f->session);
        if (mbedtls_ctr_drbg_seed(&f->drbg, mbedtls_entropy_func, &f->entropy, (const unsigned char *)"t48-cameras", 11) ||
            mbedtls_ssl_config_defaults(&f->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) {
            snprintf(err, errn, "TLS would not start");
            return -1;
        }
        mbedtls_ssl_conf_authmode(&f->conf, MBEDTLS_SSL_VERIFY_NONE);   /* a camera's own certificate */
        mbedtls_ssl_conf_rng(&f->conf, mbedtls_ctr_drbg_random, &f->drbg);
#if defined(MBEDTLS_SSL_SESSION_TICKETS) && defined(MBEDTLS_SSL_PROTO_TLS1_3) && MBEDTLS_VERSION_NUMBER >= 0x03060100
        /* take TLS 1.3's tickets, so a connection the camera closed resumes */
        mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(&f->conf, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED);
#endif
        if (mbedtls_ssl_setup(&f->ssl, &f->conf)) { snprintf(err, errn, "TLS would not start"); return -1; }
        mbedtls_ssl_set_hostname(&f->ssl, f->host);
        f->tls_made = 1;
    }
    mbedtls_ssl_set_bio(&f->ssl, f, bio_send, bio_recv, NULL);
    if (f->have_session) mbedtls_ssl_set_session(&f->ssl, &f->session);   /* resume: no key exchange */
    int r;
    while ((r = mbedtls_ssl_handshake(&f->ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        snprintf(err, errn, "TLS failed (-0x%04x)", (unsigned)-r);
        mbedtls_ssl_session_reset(&f->ssl);
        f->have_session = 0;
        return -1;
    }
    f->tls_on = 1;
    f->save_session = 1;   /* after the first answer: TLS 1.3 sends its ticket after the handshake */
    return 0;
}

/* keep what the next connection needs to skip the key exchange */
static void keep_session(fetcher *f)
{
    if (!f->tls_on || !f->save_session) return;
    f->save_session = 0;
    mbedtls_ssl_session_free(&f->session);
    mbedtls_ssl_session_init(&f->session);
    f->have_session = mbedtls_ssl_get_session(&f->ssl, &f->session) == 0;
}
#endif

static int open_conn(fetcher *f, char *err, size_t errn)
{
    if (tcp_connect(f, err, errn) < 0) return -1;
    if (f->scheme == 's') {
#ifdef CAM_TLS
        if (tls_start(f, err, errn) < 0) {
            fetch_close(f);
#if defined(MBEDTLS_SSL_PROTO_TLS1_3) && defined(MBEDTLS_SSL_PROTO_TLS1_2)
            /* Cameras that speak only TLS 1.2 (Reolink's) answer a hello that
             * also offers 1.3 by signing with RSA-PSS, which mbedTLS takes in
             * 1.3 only (-0x6600). Offered 1.2 alone, they sign the older way. */
            if (f->tls12 || !f->tls_made) return -1;
            f->tls12 = 1;
            mbedtls_ssl_conf_max_tls_version(&f->conf, MBEDTLS_SSL_VERSION_TLS1_2);
            mbedtls_ssl_session_reset(&f->ssl);
            if (tcp_connect(f, err, errn) < 0) return -1;
            if (tls_start(f, err, errn) < 0) { fetch_close(f); return -1; }
            return 0;
#else
            return -1;
#endif
        }
#else
        snprintf(err, errn, "No https in this build");
        fetch_close(f);
        return -1;
#endif
    }
    return 0;
}

static int io_write(fetcher *f, const char *b, size_t n)
{
    while (n) {
        ssize_t r;
#ifdef CAM_TLS
        if (f->tls_on) {
            r = mbedtls_ssl_write(&f->ssl, (const unsigned char *)b, n);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        } else
#endif
            r = send(f->fd, b, n, MSG_NOSIGNAL);
        if (r <= 0) return -1;
        b += r;
        n -= (size_t)r;
    }
    return 0;
}

/* refill the read buffer: >0 bytes, 0 the other end closed, -1 failed */
static int fill(fetcher *f)
{
    ssize_t r;
    f->in_pos = 0;
    for (;;) {
#ifdef CAM_TLS
        if (f->tls_on) {
            r = mbedtls_ssl_read(&f->ssl, f->in, sizeof f->in);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) r = 0;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
        } else
#endif
            r = recv(f->fd, f->in, sizeof f->in, 0);
        break;
    }
    f->in_have = r > 0 ? (size_t)r : 0;
    return r > 0 ? 1 : r == 0 ? 0 : -1;
}

/* one line without its CR LF: its length, or -1 */
static int read_line(fetcher *f, char *line, size_t max)
{
    size_t n = 0;
    for (;;) {
        if (f->in_pos == f->in_have && fill(f) <= 0) return -1;
        char c = (char)f->in[f->in_pos++];
        if (c == '\n') break;
        if (n + 1 < max) line[n++] = c;
    }
    if (n && line[n - 1] == '\r') n--;
    line[n] = 0;
    return (int)n;
}

static int grow(fetcher *f, size_t need)
{
    if (need > BODY_MAX) return -1;
    if (need <= f->cap) return 0;
    size_t c = f->cap ? f->cap : 256 * 1024;
    while (c < need) c *= 2;
    unsigned char *b = realloc(f->body, c);
    if (!b) return -1;
    f->body = b;
    f->cap = c;
    return 0;
}

/* n bytes onto the body at *len; 0, or -1 (closed, failed or too big) */
static int read_n(fetcher *f, size_t *len, size_t n)
{
    if (grow(f, *len + n + 1) < 0) return -1;
    while (n) {
        if (f->in_pos == f->in_have && fill(f) <= 0) return -1;
        size_t k = f->in_have - f->in_pos;
        if (k > n) k = n;
        memcpy(f->body + *len, f->in + f->in_pos, k);
        f->in_pos += k;
        *len += k;
        n -= k;
    }
    return 0;
}

/* ---------- logins ---------- */

void login_param(const char *h, const char *key, char *out, size_t outn)
{
    out[0] = 0;
    size_t kl = strlen(key);
    for (const char *p = h; (p = strstr(p, key)); p += kl) {
        if (p > h && (isalnum((unsigned char)p[-1]) || p[-1] == '_')) continue;
        const char *v = p + kl;
        while (*v == ' ') v++;
        if (*v != '=') continue;
        v++;
        while (*v == ' ') v++;
        size_t n;
        if (*v == '"') { v++; n = strcspn(v, "\""); }
        else n = strcspn(v, ", ");
        if (n >= outn) n = outn - 1;
        memcpy(out, v, n);
        out[n] = 0;
        return;
    }
}

/* a WWW-Authenticate header: 1 if it gives us something to try */
static int take_challenge(fetcher *f, const char *v)
{
    if (!strncasecmp(v, "Digest", 6)) {
        char qop[64], stale[16];
        login_param(v, "realm", f->realm, sizeof f->realm);
        login_param(v, "nonce", f->nonce, sizeof f->nonce);
        login_param(v, "opaque", f->opaque, sizeof f->opaque);
        login_param(v, "algorithm", f->algorithm, sizeof f->algorithm);
        login_param(v, "qop", qop, sizeof qop);
        login_param(v, "stale", stale, sizeof stale);
        f->qop_auth = strstr(qop, "auth") != NULL;
        f->nc = 0;
        f->auth = 'D';
        return 1;
    }
    if (!strncasecmp(v, "Basic", 5) && f->auth != 'D') { f->auth = 'B'; return 1; }
    return 0;
}

static void auth_header(fetcher *f, char *out, size_t outn)
{
    out[0] = 0;
    if (!f->user[0] || !f->auth) return;
    if (f->auth == 'B') {
        char up[300], b[420];
        snprintf(up, sizeof up, "%s:%s", f->user, f->pass);
        login_base64(up, b, sizeof b);
        snprintf(out, outn, "Authorization: Basic %s\r\n", b);
        return;
    }
    char a1[600], ha1[33], a2[1100], ha2[33], resp[33], cnonce[17], all[1600];
    snprintf(a1, sizeof a1, "%s:%s:%s", f->user, f->realm, f->pass);
    login_md5_hex(a1, ha1);
    snprintf(a2, sizeof a2, "GET:%s", f->path);
    login_md5_hex(a2, ha2);
    snprintf(cnonce, sizeof cnonce, "%08lx%08lx", (unsigned long)random(), (unsigned long)time(NULL));
    if (!strcasecmp(f->algorithm, "MD5-sess")) {
        snprintf(a1, sizeof a1, "%s:%s:%s", ha1, f->nonce, cnonce);
        login_md5_hex(a1, ha1);
    }
    f->nc++;
    if (f->qop_auth) snprintf(all, sizeof all, "%s:%s:%08x:%s:auth:%s", ha1, f->nonce, f->nc, cnonce, ha2);
    else snprintf(all, sizeof all, "%s:%s:%s", ha1, f->nonce, ha2);
    login_md5_hex(all, resp);
    int n = snprintf(out, outn, "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\"",
                     f->user, f->realm, f->nonce, f->path, resp);
    if (f->algorithm[0] && n > 0 && (size_t)n < outn) n += snprintf(out + n, outn - n, ", algorithm=%s", f->algorithm);
    if (f->opaque[0] && n > 0 && (size_t)n < outn) n += snprintf(out + n, outn - n, ", opaque=\"%s\"", f->opaque);
    if (f->qop_auth && n > 0 && (size_t)n < outn) n += snprintf(out + n, outn - n, ", qop=auth, nc=%08x, cnonce=\"%s\"", f->nc, cnonce);
    if (n > 0 && (size_t)n < outn) snprintf(out + n, outn - n, "\r\n");
}

/* ---------- a picture ---------- */

static int get_file(fetcher *f, size_t *len, char *err, size_t errn)
{
    FILE *fp = fopen(f->path, "rb");
    if (!fp) { snprintf(err, errn, "No such file"); return -1; }
    *len = 0;
    for (;;) {
        if (grow(f, *len + 65536) < 0) { fclose(fp); snprintf(err, errn, "Picture too big"); return -1; }
        size_t r = fread(f->body + *len, 1, 65536, fp);
        *len += r;
        if (r < 65536) break;
    }
    fclose(fp);
    return 0;
}

/* a camera's words when it sends something that is not a picture, such as a
 * Reolink's JSON: {"error": {"detail": "please login first", ...}} */
static void not_a_picture(fetcher *f, size_t len, char *err, size_t errn)
{
    f->body[len] = 0;
    char *d = strstr((char *)f->body, "\"detail\"");
    if (d && (d = strchr(d + 8, '"'))) {
        size_t n = strcspn(d + 1, "\"");
        if (n > 40) n = 40;
        snprintf(err, errn, "Camera says: %.*s", (int)n, d + 1);
        for (char *p = err; *p; p++) if ((unsigned char)*p < 32 || (unsigned char)*p > 126) *p = '?';
        return;
    }
    snprintf(err, errn, "Not a JPEG picture");
}

static int one_request(fetcher *f, size_t *len, int *status, int *again, char *err, size_t errn)
{
    char req[3200], auth[1800], line[2048];
    *again = 0;
    auth_header(f, auth, sizeof auth);
    int hostlit = strchr(f->host, ':') != NULL;
    int defport = (f->scheme == 'h' && !strcmp(f->port, "80")) || (f->scheme == 's' && !strcmp(f->port, "443"));
    snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s%s%s%s%s\r\nUser-Agent: t48-cameras\r\nAccept: image/jpeg\r\nConnection: keep-alive\r\n%s\r\n",
             f->path, hostlit ? "[" : "", f->host, hostlit ? "]" : "", defport ? "" : ":", defport ? "" : f->port, auth);
    int reused = f->fd >= 0;
    if (!reused && open_conn(f, err, errn) < 0) return -1;
    if (io_write(f, req, strlen(req)) < 0 || read_line(f, line, sizeof line) < 0) {
        fetch_close(f);
        if (reused) { *again = 1; return -1; }   /* the camera had closed the one we kept: once more on a new one */
        snprintf(err, errn, "No answer");
        return -1;
    }
    if (strncmp(line, "HTTP/1.", 7) || strlen(line) < 12) { fetch_close(f); snprintf(err, errn, "Not HTTP"); return -1; }
    *status = atoi(line + 9);
    long long clen = -1;
    int chunked = 0, closing = !strncmp(line, "HTTP/1.0", 8), challenged = 0;
    for (;;) {
        int n = read_line(f, line, sizeof line);
        if (n < 0) { fetch_close(f); snprintf(err, errn, "Cut off"); return -1; }
        if (n == 0) break;
        char *v = strchr(line, ':');
        if (!v) continue;
        *v++ = 0;
        while (*v == ' ' || *v == '\t') v++;
        if (!strcasecmp(line, "Content-Length")) clen = atoll(v);
        else if (!strcasecmp(line, "Transfer-Encoding") && strcasestr(v, "chunked")) chunked = 1;
        else if (!strcasecmp(line, "Connection")) {
            if (strcasestr(v, "close")) closing = 1;
            else if (strcasestr(v, "keep-alive")) closing = 0;
        } else if (!strcasecmp(line, "WWW-Authenticate") && *status == 401) challenged |= take_challenge(f, v);
    }
    *len = 0;
    int bad = 0;
    if (chunked) {
        for (;;) {
            if (read_line(f, line, sizeof line) < 0) { bad = 1; break; }
            unsigned long n = strtoul(line, NULL, 16);
            if (!n) { while (read_line(f, line, sizeof line) > 0) {} break; }   /* trailers, then the blank line */
            if (read_n(f, len, n) < 0 || read_line(f, line, sizeof line) < 0) { bad = 1; break; }
        }
    } else if (clen >= 0) {
        bad = clen > BODY_MAX || read_n(f, len, (size_t)clen) < 0;
    } else if (*status != 204 && *status != 304) {
        closing = 1;   /* the body is everything up to the close */
        for (;;) {
            if (f->in_pos == f->in_have && fill(f) <= 0) break;
            size_t k = f->in_have - f->in_pos;
            if (grow(f, *len + k + 1) < 0) { bad = 1; break; }
            memcpy(f->body + *len, f->in + f->in_pos, k);
            *len += k;
            f->in_pos = f->in_have;
        }
    }
    if (bad) { fetch_close(f); snprintf(err, errn, *len >= BODY_MAX ? "Picture too big" : "Cut off"); return -1; }
#ifdef CAM_TLS
    keep_session(f);
#endif
    if (closing) fetch_close(f);
    if (*status == 401 && challenged && f->user[0]) *again = 2;
    return 0;
}

int fetch_get(fetcher *f, unsigned char **body, size_t *len, char *err, size_t errn)
{
    *len = 0;
    if (!f->scheme) { snprintf(err, errn, "Not an address"); return -1; }
    if (f->scheme == 'f') {
        if (get_file(f, len, err, errn) < 0) return -1;
    } else {
        int status = 0, again = 0, logins = 0;
        for (int tries = 0; tries < 4; tries++) {
            if (one_request(f, len, &status, &again, err, errn) < 0 && !again) return -1;
            if (again == 1) continue;                    /* a new connection */
            if (again == 2 && logins++ == 0) continue;   /* answer the login it asked for, once */
            break;
        }
        if (status == 401 || status == 403) { snprintf(err, errn, "Login refused"); return -1; }
        if (status == 404) { snprintf(err, errn, "Not found (HTTP 404)"); return -1; }
        if (status != 200) { snprintf(err, errn, status ? "HTTP %d" : "No answer", status); return -1; }
    }
    if (*len < 4 || f->body[0] != 0xFF || f->body[1] != 0xD8) {
        if (*len) not_a_picture(f, *len, err, errn);
        else snprintf(err, errn, "Empty answer");
        return -1;
    }
    *body = f->body;
    return 0;
}
