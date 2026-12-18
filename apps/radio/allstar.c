// SPDX-License-Identifier: AGPL-3.0-or-later
/* allstar: AllStarLink as an app. See allstar.h; ported from the owner's
 * esp32-allstar host (GPL-3.0-or-later). */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "allstar.h"
#include "md5.h"

#ifdef AS_TLS
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/version.h>
#include <mbedtls/x509_crt.h>
#if MBEDTLS_VERSION_MAJOR >= 3 && defined(MBEDTLS_PSA_CRYPTO_C)
#include <psa/crypto.h>
#endif
#endif

/* ---------- G.711 (ITU-T), after the reference implementation ---------- */

int16_t as_unulaw(uint8_t u)
{
    u = (uint8_t)~u;
    int t = (((u & 0x0F) << 3) + 0x84) << ((u & 0x70) >> 4);
    return (int16_t)((u & 0x80) ? (0x84 - t) : (t - 0x84));
}

int16_t as_unalaw(uint8_t a)
{
    a ^= 0x55;
    int t = (a & 0x0F) << 4, seg = (a & 0x70) >> 4;
    if (seg == 0) t += 8;
    else { t += 0x108; if (seg > 1) t <<= (seg - 1); }
    return (int16_t)((a & 0x80) ? t : -t);
}

uint8_t as_ulaw(int16_t pcm)
{
    static const int16_t end[8] = {0x3F, 0x7F, 0xFF, 0x1FF, 0x3FF, 0x7FF, 0xFFF, 0x1FFF};
    int v = pcm >> 2, mask = 0xFF, seg = 0;
    if (v < 0) { v = -v; mask = 0x7F; }
    if (v > 8159) v = 8159;
    v += 0x84 >> 2;
    while (seg < 8 && v > end[seg]) seg++;
    if (seg >= 8) return (uint8_t)(0x7F ^ mask);
    return (uint8_t)(((seg << 4) | ((v >> (seg + 1)) & 0x0F)) ^ mask);
}

uint8_t as_alaw(int16_t pcm)
{
    static const int16_t end[8] = {0x1F, 0x3F, 0x7F, 0xFF, 0x1FF, 0x3FF, 0x7FF, 0xFFF};
    int v = pcm >> 3, mask = 0xD5, seg = 0;
    if (v < 0) { mask = 0x55; v = -v - 1; }
    while (seg < 8 && v > end[seg]) seg++;
    if (seg >= 8) return (uint8_t)(0x7F ^ mask);
    int a = seg << 4;
    a |= seg < 2 ? (v >> 1) & 0x0F : (v >> seg) & 0x0F;
    return (uint8_t)(a ^ mask);
}

/* ---------- names and numbers ---------- */

int as_callsign_ok(const char *c)
{
    int n = 0;
    for (; c[n]; n++)
        if (!((c[n] >= 'a' && c[n] <= 'z') || (c[n] >= 'A' && c[n] <= 'Z') || (c[n] >= '0' && c[n] <= '9'))) return 0;
    return n >= 1 && n <= 64;
}

int as_node_ok(const char *s)
{
    int n = 0;
    for (; s[n]; n++) if (s[n] < '0' || s[n] > '9') return 0;
    return n >= 1 && n <= AS_NODE_MAX;
}

void as_uuid4(const uint8_t r[16], char out[37])
{
    uint8_t b[16];
    int k = 0;
    memcpy(b, r, 16);
    b[6] = (uint8_t)((b[6] & 0x0F) | 0x40);
    b[8] = (uint8_t)((b[8] & 0x3F) | 0x80);
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[k++] = '-';
        k += snprintf(out + k, 3, "%02x", b[i]);
    }
    out[k] = 0;
}

int as_uuid_ok(const char *s)
{
    if (strlen(s) != 36) return 0;
    for (int i = 0; i < 36; i++) {
        char c = s[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return 0; continue; }
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return s[14] == '4' && strchr("89ab", s[19]) != NULL;
}

/* ---------- App Authentication ---------- */

static int json_str(char *out, int cap, const char *s)
{
    int k = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (k + 7 >= cap) return -1;
        if (c == '"' || c == '\\') { out[k++] = '\\'; out[k++] = (char)c; }
        else if (c < 0x20) k += snprintf(out + k, (size_t)(cap - k), "\\u%04x", c);
        else out[k++] = (char)c;
    }
    out[k] = 0;
    return k;
}

int as_token_request(char *out, int cap, const char *callsign, const char *password, const char *client_id)
{
    char u[140], p[140], c[100];
    if (json_str(u, sizeof u, callsign) < 0 || json_str(p, sizeof p, password) < 0 || json_str(c, sizeof c, client_id) < 0) return -1;
    int n = snprintf(out, (size_t)cap, "{\"username\":\"%s\",\"password\":\"%s\",\"client-id\":\"%s\"}", u, p, c);
    return n < 0 || n >= cap ? -1 : n;
}

/* the string value of key in a flat JSON object, or the literal true/false/null; 0 if absent */
static int flat_get(const char *b, int len, const char *key, char *out, int n, int *is_str)
{
    char k[64];
    int kl = snprintf(k, sizeof k, "\"%s\"", key);
    for (int i = 0; i + kl < len; i++) {
        if (memcmp(b + i, k, (size_t)kl)) continue;
        int j = i + kl;
        while (j < len && (b[j] == ' ' || b[j] == '\n' || b[j] == '\r' || b[j] == '\t')) j++;
        if (j >= len || b[j] != ':') continue;
        j++;
        while (j < len && (b[j] == ' ' || b[j] == '\n' || b[j] == '\r' || b[j] == '\t')) j++;
        int o = 0;
        *is_str = j < len && b[j] == '"';
        if (*is_str) {
            for (j++; j < len && b[j] != '"' && o + 1 < n; j++) {
                if (b[j] == '\\' && j + 1 < len) j++;
                out[o++] = b[j];
            }
        } else {
            while (j < len && strchr(",} \r\n\t", b[j]) == NULL && o + 1 < n) out[o++] = b[j++];
        }
        out[o] = 0;
        return 1;
    }
    return 0;
}

int as_token_parse(const char *body, int len, char *token, int tn, char *why, int wn)
{
    char v[96];
    int s;
    token[0] = 0;
    if (len < 2 || body[0] != '{') { snprintf(why, (size_t)wn, "Bad answer from AllStarLink"); return -1; }
    if (!flat_get(body, len, "status", v, sizeof v, &s) || s || strcmp(v, "true")) {
        snprintf(why, (size_t)wn, "AllStarLink login refused");
        return -1;
    }
    if (!flat_get(body, len, "auth-token", v, sizeof v, &s) || !s || !v[0] || (int)strlen(v) > 64 || (int)strlen(v) >= tn) {
        snprintf(why, (size_t)wn, "No token from AllStarLink");
        return -1;
    }
    snprintf(token, (size_t)tn, "%s", v);
    return 0;
}

/* ---------- DNS ---------- */

void as_srv_name(const char *node, char *out, int n) { snprintf(out, (size_t)n, "_iax._udp.%s.nodes.allstarlink.org", node); }

static int get16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) << 16 | (uint32_t)get16(p + 2); }

/* a name at *off, pointers followed; *off moves past it as it is written there */
static int dns_name(const uint8_t *m, int len, int *off, char *out, int n)
{
    int o = 0, at = *off, jumped = 0, hops = 0;
    if (n) out[0] = 0;
    for (;;) {
        if (at >= len) return -1;
        int l = m[at];
        if (l == 0) { if (!jumped) *off = at + 1; break; }
        if ((l & 0xC0) == 0xC0) {
            if (at + 1 >= len || ++hops > 16) return -1;
            if (!jumped) *off = at + 2;
            jumped = 1;
            at = (l & 0x3F) << 8 | m[at + 1];
            continue;
        }
        if (at + 1 + l > len) return -1;
        if (o && o + 1 < n) out[o++] = '.';
        for (int i = 0; i < l && o + 1 < n; i++) out[o++] = (char)m[at + 1 + i];
        if (n) out[o] = 0;
        at += 1 + l;
    }
    return 0;
}

int as_srv_parse(const uint8_t *m, int len, char *target, int tn, int *port, struct in_addr *addr)
{
    if (len < 12) return -1;
    int rcode = m[3] & 0x0F, qd = get16(m + 4), an = get16(m + 6), ns = get16(m + 8), ar = get16(m + 10), off = 12;
    int best_prio = 0x10000, best_weight = -1, found = 0;
    char name[256];
    addr->s_addr = 0;
    if (rcode == 3) return 0;   /* no such name: not in the directory */
    if (rcode) return -1;
    for (int i = 0; i < qd; i++) {
        if (dns_name(m, len, &off, name, sizeof name) < 0 || off + 4 > len) return -1;
        off += 4;
    }
    /* the answers, then the authority and additional records, where an A for the target may be */
    struct { char name[256]; uint32_t ip; } a[8];
    int na = 0;
    for (int i = 0; i < an + ns + ar; i++) {
        if (dns_name(m, len, &off, name, sizeof name) < 0 || off + 10 > len) return -1;
        int type = get16(m + off), rdl = get16(m + off + 8), rd = off + 10;
        if (rd + rdl > len) return -1;
        if (type == 33 && rdl >= 7 && i < an) {   /* SRV */
            int prio = get16(m + rd), weight = get16(m + rd + 2), p = get16(m + rd + 4), t = rd + 6;
            char tg[256];
            if (dns_name(m, len, &t, tg, sizeof tg) < 0) return -1;
            if (prio < best_prio || (prio == best_prio && weight > best_weight)) {
                best_prio = prio;
                best_weight = weight;
                *port = p;
                snprintf(target, (size_t)tn, "%s", tg);
                found = 1;
            }
        } else if (type == 1 && rdl == 4 && na < 8) {   /* A */
            snprintf(a[na].name, sizeof a[na].name, "%s", name);
            memcpy(&a[na].ip, m + rd, 4);
            na++;
        }
        off = rd + rdl;
    }
    if (!found) return 0;
    for (int i = 0; i < na; i++) if (!strcasecmp(a[i].name, target)) { addr->s_addr = a[i].ip; break; }
    return 1;
}

/* ---------- HTTP, blocking, for the token ---------- */

struct conn {
    int fd;
#ifdef AS_TLS
    int tls;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt ca;
#endif
};

#ifdef AS_TLS
static int bio_send(void *ctx, const unsigned char *b, size_t n)
{
    ssize_t r = send(((struct conn *)ctx)->fd, b, n, MSG_NOSIGNAL);
    return r < 0 ? MBEDTLS_ERR_NET_SEND_FAILED : (int)r;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n)
{
    ssize_t r = recv(((struct conn *)ctx)->fd, b, n, 0);
    return r < 0 ? MBEDTLS_ERR_NET_RECV_FAILED : (int)r;
}

/* the CA list read by hand: no file functions needed from mbedTLS */
static int load_ca(mbedtls_x509_crt *ca, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 4 << 20) { fclose(f); return -1; }
    unsigned char *b = malloc((size_t)n + 1);
    int ok = b && fread(b, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    if (!ok) { free(b); return -1; }
    b[n] = 0;
    int r = mbedtls_x509_crt_parse(ca, b, (size_t)n + 1);   /* positive: some certificates skipped, the rest kept */
    free(b);
    return r < 0 ? -1 : 0;
}
#endif

static int c_write(struct conn *c, const char *b, int n)
{
#ifdef AS_TLS
    if (c->tls) {
        int at = 0;
        while (at < n) {
            int r = mbedtls_ssl_write(&c->ssl, (const unsigned char *)b + at, (size_t)(n - at));
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            if (r <= 0) return -1;
            at += r;
        }
        return 0;
    }
#endif
    return send(c->fd, b, (size_t)n, MSG_NOSIGNAL) == n ? 0 : -1;
}

static int c_read(struct conn *c, char *b, int n)
{
#ifdef AS_TLS
    if (c->tls) {
        for (;;) {
            int r = mbedtls_ssl_read(&c->ssl, (unsigned char *)b, (size_t)n);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
            if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
            if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
            return r < 0 ? -1 : r;
        }
    }
#endif
    ssize_t r = recv(c->fd, b, (size_t)n, 0);
    return r < 0 ? -1 : (int)r;
}

static void c_close(struct conn *c)
{
#ifdef AS_TLS
    if (c->tls) {
        mbedtls_ssl_close_notify(&c->ssl);
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->conf);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
        mbedtls_x509_crt_free(&c->ca);
        c->tls = 0;
    }
#endif
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
}

/* chunked transfer coding, undone in place; the length */
static int dechunk(char *b, int n)
{
    int in = 0, out = 0;
    while (in < n) {
        char *end;
        long sz = strtol(b + in, &end, 16);
        char *nl = memchr(b + in, '\n', (size_t)(n - in));
        if (!nl || end == b + in || sz < 0) break;
        in = (int)(nl - b) + 1;
        if (sz == 0 || in + sz > n) break;
        memmove(b + out, b + in, (size_t)sz);
        out += (int)sz;
        in += (int)sz;
        if (in < n && b[in] == '\r') in++;
        if (in < n && b[in] == '\n') in++;
    }
    b[out] = 0;
    return out;
}

int as_http_post(const char *url, const char *body, const char *ca_file, char *out, int on, char *why, int wn)
{
    char host[128], port[8], path[256];
    int tls = !strncmp(url, "https://", 8);
    const char *h = url + (tls ? 8 : !strncmp(url, "http://", 7) ? 7 : 0);
    if (h == url) { snprintf(why, (size_t)wn, "Bad token address"); return -1; }
    const char *slash = strchr(h, '/'), *colon = strchr(h, ':');
    if (!slash) slash = h + strlen(h);
    if (colon && colon < slash) {
        snprintf(host, sizeof host, "%.*s", (int)(colon - h), h);
        snprintf(port, sizeof port, "%.*s", (int)(slash - colon - 1), colon + 1);
    } else {
        snprintf(host, sizeof host, "%.*s", (int)(slash - h), h);
        snprintf(port, sizeof port, "%s", tls ? "443" : "80");
    }
    snprintf(path, sizeof path, "%s", *slash ? slash : "/");
#ifndef AS_TLS
    if (tls) { (void)ca_file; snprintf(why, (size_t)wn, "No TLS in this build"); return -1; }
#endif
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) { snprintf(why, (size_t)wn, "%s not found", host); return -1; }
    struct conn c;
    memset(&c, 0, sizeof c);
    c.fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = {10, 0};
    if (c.fd >= 0) { setsockopt(c.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(c.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv); }
    if (c.fd < 0 || connect(c.fd, res->ai_addr, res->ai_addrlen) < 0) {
        freeaddrinfo(res);
        c_close(&c);
        snprintf(why, (size_t)wn, "Cannot reach %s", host);
        return -1;
    }
    freeaddrinfo(res);
#ifdef AS_TLS
    if (tls) {
#if MBEDTLS_VERSION_MAJOR >= 3 && defined(MBEDTLS_PSA_CRYPTO_C)
        psa_crypto_init();
#endif
        c.tls = 1;
        mbedtls_ssl_init(&c.ssl);
        mbedtls_ssl_config_init(&c.conf);
        mbedtls_entropy_init(&c.entropy);
        mbedtls_ctr_drbg_init(&c.drbg);
        mbedtls_x509_crt_init(&c.ca);
        /* the password goes in the request: the server must be who it says it is */
        if (load_ca(&c.ca, ca_file) < 0) { c_close(&c); snprintf(why, (size_t)wn, "No CA list"); return -1; }
        if (mbedtls_ctr_drbg_seed(&c.drbg, mbedtls_entropy_func, &c.entropy, (const unsigned char *)"t48-radio", 9) ||
            mbedtls_ssl_config_defaults(&c.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) {
            c_close(&c);
            snprintf(why, (size_t)wn, "TLS would not start");
            return -1;
        }
        mbedtls_ssl_conf_authmode(&c.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&c.conf, &c.ca, NULL);
        mbedtls_ssl_conf_rng(&c.conf, mbedtls_ctr_drbg_random, &c.drbg);
        if (mbedtls_ssl_setup(&c.ssl, &c.conf) || mbedtls_ssl_set_hostname(&c.ssl, host)) {
            c_close(&c);
            snprintf(why, (size_t)wn, "TLS would not start");
            return -1;
        }
        mbedtls_ssl_set_bio(&c.ssl, &c, bio_send, bio_recv, NULL);
        int r;
        while ((r = mbedtls_ssl_handshake(&c.ssl)) != 0) {
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            c_close(&c);
            snprintf(why, (size_t)wn, r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ? "%s's certificate not trusted" : "TLS to %s failed", host);
            return -1;
        }
    }
#endif
    char req[1024];
    int bl = (int)strlen(body);
    int n = snprintf(req, sizeof req, "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: T48-Radio\r\nContent-Type: application/json\r\n"
                     "Accept: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", path, host, bl);
    if (n >= (int)sizeof req || c_write(&c, req, n) < 0 || c_write(&c, body, bl) < 0) {
        c_close(&c);
        snprintf(why, (size_t)wn, "Cannot send to %s", host);
        return -1;
    }
    char *b = malloc(16384);
    int got = 0, r;
    if (!b) { c_close(&c); snprintf(why, (size_t)wn, "Out of memory"); return -1; }
    while (got < 16383 && (r = c_read(&c, b + got, 16383 - got)) > 0) got += r;
    c_close(&c);
    b[got] = 0;
    int status = 0;
    char *he = strstr(b, "\r\n\r\n");
    if (got < 12 || strncmp(b, "HTTP/1.", 7) || !he || sscanf(b + 9, "%d", &status) != 1) {
        free(b);
        snprintf(why, (size_t)wn, "Bad answer from %s", host);
        return -1;
    }
    *he = 0;
    char *bd = he + 4;
    int bn = got - (int)(bd - b);
    for (char *p = b; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);   /* the headers, in lower case */
    if (strstr(b, "\ntransfer-encoding: chunked")) bn = dechunk(bd, bn);
    snprintf(out, (size_t)on, "%.*s", bn, bd);
    free(b);
    return status;
}

/* ---------- app_rpt's text frames ---------- */

enum as_text as_text_kind(const char *t, int len)
{
    while (len && (t[len - 1] == 0 || t[len - 1] == '\r' || t[len - 1] == '\n')) len--;
    if (len == 9 && !memcmp(t, "!NEWKEY1!", 9)) return AS_TEXT_NEWKEY1;
    if (len == 8 && !memcmp(t, "!NEWKEY!", 8)) return AS_TEXT_NEWKEY;
    if (len == 14 && !memcmp(t, "!!DISCONNECT!!", 14)) return AS_TEXT_DISCONNECT;
    if (len >= 2 && t[0] == 'L' && t[1] == ' ') return AS_TEXT_LINKS;
    return AS_TEXT_OTHER;
}

/* ---------- IAX2 (RFC 5456) ---------- */

enum { FT_DTMF = 1, FT_VOICE = 2, FT_CONTROL = 4, FT_IAX = 6, FT_TEXT = 7 };
enum { NEW = 1, PING = 2, PONG = 3, ACK = 4, HANGUP = 5, REJECT = 6, ACCEPT = 7, AUTHREQ = 8, AUTHREP = 9, INVAL = 10,
       LAGRQ = 11, LAGRP = 12, VNAK = 18, CALLTOKEN = 40 };
enum { CTL_HANGUP = 1, CTL_ANSWER = 4, CTL_BUSY = 5, CTL_CONGESTION = 8, CTL_RADIO_KEY = 12, CTL_RADIO_UNKEY = 13 };
enum { IE_CALLED_NUMBER = 1, IE_CALLING_NUMBER = 2, IE_CALLING_NAME = 4, IE_USERNAME = 6, IE_PASSWORD = 7, IE_CAPABILITY = 8,
       IE_FORMAT = 9, IE_VERSION = 11, IE_AUTHMETHODS = 14, IE_CHALLENGE = 15, IE_MD5_RESULT = 16, IE_CAUSE = 22,
       IE_CAUSECODE = 42, IE_CALLTOKEN = 54 };
enum { AUTH_PLAINTEXT = 1, AUTH_MD5 = 2 };
#define FULL 12
#define MINI 4
#define FIRST_RETRY_MS 500
#define MAX_INTERVAL_MS 3000
#define PING_MS 10000
#define DEAD_MS 30000
#define MAX_TRIES 8

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }

/* information elements: type, length, data */
struct ies { uint8_t b[512]; int n; };
static void ie_add(struct ies *e, int type, const void *d, int len)
{
    if (len > 255) len = 255;
    if (e->n + 2 + len > (int)sizeof e->b) return;
    e->b[e->n++] = (uint8_t)type;
    e->b[e->n++] = (uint8_t)len;
    if (len) memcpy(e->b + e->n, d, (size_t)len);
    e->n += len;
}
static void ie_str(struct ies *e, int type, const char *s) { ie_add(e, type, s, (int)strlen(s)); }
static void ie_u16(struct ies *e, int type, uint32_t v) { uint8_t b[2]; put16(b, v); ie_add(e, type, b, 2); }
static void ie_u32(struct ies *e, int type, uint32_t v) { uint8_t b[4]; put32(b, v); ie_add(e, type, b, 4); }

/* elements whole to the end: 1, else 0 */
static int ie_ok(const uint8_t *p, int n)
{
    int i = 0;
    while (i < n) {
        if (i + 2 > n || i + 2 + p[i + 1] > n) return 0;
        i += 2 + p[i + 1];
    }
    return 1;
}
/* the last element of this type */
static const uint8_t *ie_find(const uint8_t *p, int n, int type, int *len)
{
    const uint8_t *f = NULL;
    for (int i = 0; i + 2 <= n && i + 2 + p[i + 1] <= n; i += 2 + p[i + 1])
        if (p[i] == type) { f = p + i + 2; *len = p[i + 1]; }
    return f;
}

static uint8_t format_subclass(uint32_t f)
{
    int s = 0;
    while (s < 31 && !((f >> s) & 1)) s++;
    return (uint8_t)(0x80 | s);
}
static uint32_t subclass_format(uint8_t sub)
{
    if (!(sub & 0x80)) return sub;
    int s = sub & 0x7F;
    return s < 32 ? 1u << s : 0;
}

static uint32_t rel(const struct iax *x, uint32_t now) { return now - x->start; }

static void set_state(struct iax *x, enum iax_state s, const char *why)
{
    if (x->state == s) return;
    x->state = s;
    if (why) snprintf(x->why, sizeof x->why, "%s", why);
    if (x->on_state) x->on_state(x->ctx, s, why ? why : "");
}

static void close_(struct iax *x, const char *why)
{
    x->npending = 0;
    set_state(x, IAX_CLOSED, why);
}

static void out(struct iax *x, const uint8_t *f, int n)
{
    x->frames_out++;
    if (x->send) x->send(x->ctx, f, n);
}

/* a full frame; a reliable one takes a sequence number and is sent again until acknowledged */
static void send_full(struct iax *x, int type, int sub, uint32_t ts, const uint8_t *p, int len, int reliable, uint32_t now)
{
    uint8_t f[IAX_FRAME_MAX];
    if (FULL + len > IAX_FRAME_MAX) return;
    put16(f, 0x8000 | x->scall);
    put16(f + 2, x->dcall);
    put32(f + 4, ts);
    f[8] = x->oseq;
    f[9] = x->iseq;
    f[10] = (uint8_t)type;
    f[11] = (uint8_t)sub;
    if (len) memcpy(f + FULL, p, (size_t)len);
    if (reliable) {
        /* bookkeeping first: a reply delivered before out() returns finds it up to date */
        if (x->npending < IAX_PENDING) {
            struct iax_pending *q = &x->pending[x->npending++];
            memcpy(q->frame, f, (size_t)(FULL + len));
            q->len = FULL + len;
            q->oseq = x->oseq;
            q->sent_at = now;
            q->interval = FIRST_RETRY_MS;
            q->tries = 0;
        }
        x->oseq++;
    }
    out(x, f, FULL + len);
}

static void send_new(struct iax *x, uint32_t now, int empty_token)
{
    struct ies e = {.n = 0};
    ie_u16(&e, IE_VERSION, 2);
    if (x->cfg.called_number[0]) ie_str(&e, IE_CALLED_NUMBER, x->cfg.called_number);
    ie_str(&e, IE_CALLING_NUMBER, x->cfg.calling_number);
    ie_str(&e, IE_CALLING_NAME, x->cfg.calling_name);
    ie_str(&e, IE_USERNAME, x->cfg.username);
    ie_u32(&e, IE_CAPABILITY, x->cfg.format);
    ie_u32(&e, IE_FORMAT, x->cfg.format);
    /* an empty call token asks the node for one; one that has no call tokens ignores it */
    ie_add(&e, IE_CALLTOKEN, x->token, empty_token ? 0 : x->token_len);
    if (x->sent_new) { x->npending = 0; x->oseq = 0; }   /* the same NEW again, with the token: the same number */
    x->sent_new = 1;
    send_full(x, FT_IAX, NEW, rel(x, now), e.b, e.n, 1, now);
}

void iax_md5_result(const char *challenge, int clen, const char *secret, char out[33])
{
    char s[400];
    uint8_t d[16];
    int sl = (int)strlen(secret);
    if (clen > 255) clen = 255;
    if (sl > 128) sl = 128;
    memcpy(s, challenge, (size_t)clen);
    memcpy(s + clen, secret, (size_t)sl);
    md5(s, (size_t)(clen + sl), d);
    for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
}

void iax_connect(struct iax *x, const struct iax_cfg *cfg, uint16_t scall, uint32_t now)
{
    void (*s)(void *, const uint8_t *, int) = x->send;
    void (*st)(void *, enum iax_state, const char *) = x->on_state;
    void (*v)(void *, uint32_t, const uint8_t *, int) = x->on_voice;
    void (*k)(void *, int) = x->on_key;
    void (*t)(void *, const char *, int) = x->on_text;
    void *ctx = x->ctx;
    memset(x, 0, sizeof *x);
    x->send = s; x->on_state = st; x->on_voice = v; x->on_key = k; x->on_text = t; x->ctx = ctx;
    x->cfg = *cfg;
    x->scall = (uint16_t)(scall & 0x7FFF);
    if (!x->scall) x->scall = 1;
    x->start = now;
    x->format = cfg->format;
    x->full_next = 1;
    x->last_rx = x->last_ping = now;
    x->state = IAX_CONNECTING;   /* before sending: a reply can come before this returns */
    if (x->on_state) x->on_state(x->ctx, IAX_CONNECTING, "");
    send_new(x, now, 1);
}

void iax_poll(struct iax *x, uint32_t now)
{
    if (x->state == IAX_IDLE || x->state == IAX_CLOSED) return;
    for (int i = 0; i < x->npending; i++) {
        struct iax_pending *q = &x->pending[i];
        if (now - q->sent_at < q->interval) continue;
        if (q->tries >= MAX_TRIES) { close_(x, x->state == IAX_CLOSING ? "Hangup not acknowledged" : "No answer from node"); return; }
        q->tries++;
        q->sent_at = now;
        q->interval = q->interval * 2 > MAX_INTERVAL_MS ? MAX_INTERVAL_MS : q->interval * 2;
        q->frame[2] |= 0x80;   /* R: sent again */
        out(x, q->frame, q->len);
        x->retransmits++;
    }
    if (x->state == IAX_UP) {
        if (now - x->last_ping >= PING_MS) {
            x->last_ping = now;
            send_full(x, FT_IAX, PING, rel(x, now), NULL, 0, 1, now);
        }
        if (now - x->last_rx >= DEAD_MS) close_(x, "Node stopped answering");
    }
}

int iax_voice(struct iax *x, const uint8_t *d, int len, uint32_t now)
{
    if (x->state != IAX_UP || len > IAX_FRAME_MAX - FULL) return -1;
    uint32_t wall = rel(x, now);
    if (!x->talk) {
        x->talk = 1;
        x->full_next = 1;
        /* from wall time, but never back past the last frame sent */
        x->voice_ts = x->have_voice_ts && (int32_t)(wall - (x->last_voice_ts + 20)) < 0 ? x->last_voice_ts + 20 : wall;
    } else if ((int32_t)(wall - x->voice_ts) > 100) {
        x->voice_ts = wall;   /* well behind real time: start again from it */
        x->full_next = 1;
    }
    uint32_t ts = x->voice_ts;
    x->voice_ts += 20;
    x->last_voice_ts = ts;
    x->have_voice_ts = 1;
    if (x->full_next || (ts >> 16) != (x->last_full_voice_ts >> 16)) {
        x->full_next = 0;
        x->last_full_voice_ts = ts;
        send_full(x, FT_VOICE, format_subclass(x->format), ts, d, len, 1, now);
    } else {
        uint8_t f[IAX_FRAME_MAX];
        put16(f, x->scall);   /* F clear: a mini frame */
        put16(f + 2, ts & 0xFFFF);
        memcpy(f + MINI, d, (size_t)len);
        out(x, f, MINI + len);
    }
    x->voice_out++;
    return 0;
}

void iax_end_talk(struct iax *x) { x->talk = 0; }

void iax_key(struct iax *x, int keyed, uint32_t now)
{
    if (x->state != IAX_UP) return;
    send_full(x, FT_CONTROL, keyed ? CTL_RADIO_KEY : CTL_RADIO_UNKEY, rel(x, now), NULL, 0, 1, now);
    if (!keyed) iax_end_talk(x);
}

void iax_text(struct iax *x, const char *t, uint32_t now)
{
    if (x->state != IAX_UP) return;
    send_full(x, FT_TEXT, 0, rel(x, now), (const uint8_t *)t, (int)strlen(t), 1, now);
}

void iax_hangup(struct iax *x, uint32_t now)
{
    if (x->state == IAX_IDLE || x->state == IAX_CLOSED || x->state == IAX_CLOSING) return;
    struct ies e = {.n = 0};
    uint8_t code = 16;
    ie_str(&e, IE_CAUSE, "Normal Clearing");
    ie_add(&e, IE_CAUSECODE, &code, 1);
    set_state(x, IAX_CLOSING, "Hung up");
    send_full(x, FT_IAX, HANGUP, rel(x, now), e.b, e.n, 1, now);
}

/* everything before next (mod 256) has arrived */
static void acked_to(struct iax *x, uint8_t next)
{
    int k = 0;
    while (k < x->npending && (uint8_t)(next - x->pending[k].oseq) != 0 && (uint8_t)(next - x->pending[k].oseq) < 128) k++;
    if (k) { memmove(x->pending, x->pending + k, sizeof x->pending[0] * (size_t)(x->npending - k)); x->npending -= k; }
}

static void on_iax(struct iax *x, int sub, const uint8_t *p, int n, uint32_t peer_ts, uint32_t now)
{
    int l;
    const uint8_t *v;
    switch (sub) {
    case AUTHREQ: {
        if (x->state != IAX_CONNECTING || !ie_ok(p, n)) { x->bad_frames++; return; }
        v = ie_find(p, n, IE_AUTHMETHODS, &l);
        int methods = v && l == 2 ? get16(v) : 0;
        struct ies e = {.n = 0};
        if (methods & AUTH_MD5) {
            char r[33];
            const uint8_t *ch = ie_find(p, n, IE_CHALLENGE, &l);
            iax_md5_result(ch ? (const char *)ch : "", ch ? l : 0, x->cfg.secret, r);
            ie_str(&e, IE_MD5_RESULT, r);
        } else if (methods & AUTH_PLAINTEXT) {
            ie_str(&e, IE_PASSWORD, x->cfg.secret);
        } else {
            close_(x, "Node wants authentication not supported");
            return;
        }
        set_state(x, IAX_AUTH, NULL);   /* first: a reply may come before send returns */
        send_full(x, FT_IAX, AUTHREP, rel(x, now), e.b, e.n, 1, now);
        break;
    }
    case ACCEPT:
        if (!ie_ok(p, n)) { x->bad_frames++; return; }
        if ((v = ie_find(p, n, IE_FORMAT, &l)) && l == 4 && get32(v)) x->format = get32(v);
        set_state(x, IAX_UP, NULL);
        break;
    case REJECT:
    case HANGUP: {
        char why[96], cause[64] = "";
        if (ie_ok(p, n) && (v = ie_find(p, n, IE_CAUSE, &l))) snprintf(cause, sizeof cause, "%.*s", l, (const char *)v);
        snprintf(why, sizeof why, "%s%s%s", sub == REJECT ? "Refused by node" : "Node hung up", cause[0] ? ": " : "", cause);
        x->by_peer = 1;
        close_(x, why);
        break;
    }
    /* PONG and LAGRP give back the request's time, and are reliable */
    case PING: send_full(x, FT_IAX, PONG, peer_ts, NULL, 0, 1, now); break;
    case LAGRQ: send_full(x, FT_IAX, LAGRP, peer_ts, NULL, 0, 1, now); break;
    }
}

static void on_full(struct iax *x, const uint8_t *d, int n, uint32_t now)
{
    int src = get16(d) & 0x7FFF, dst = get16(d + 2) & 0x7FFF;
    uint32_t ts = get32(d + 4);
    uint8_t oseq = d[8], iseq = d[9], type = d[10], sub = d[11];
    const uint8_t *p = d + FULL;
    int pl = n - FULL;

    /* CALLTOKEN comes before the node has a call: matched on our number alone */
    if (type == FT_IAX && sub == CALLTOKEN) {
        int l;
        const uint8_t *t;
        if (dst != x->scall || x->state != IAX_CONNECTING) return;
        if (!ie_ok(p, pl) || !(t = ie_find(p, pl, IE_CALLTOKEN, &l))) { x->bad_frames++; return; }
        memcpy(x->token, t, (size_t)l);
        x->token_len = l;
        x->last_rx = now;
        send_new(x, now, 0);
        return;
    }
    if (dst != x->scall) return;   /* not our call */
    if (!x->dcall) x->dcall = (uint16_t)src;   /* its first answer gives its call number */
    else if (src != x->dcall) return;
    x->last_rx = now;
    acked_to(x, iseq);   /* every full frame says how far it has got with ours */
    if (type == FT_IAX && sub == ACK) {
        if (x->state == IAX_CLOSING && !x->npending) close_(x, "Hung up");
        return;
    }
    if (type == FT_IAX && (sub == INVAL || sub == VNAK)) {
        if (sub == VNAK)   /* a gap: everything from the one it names, again */
            for (int i = 0; i < x->npending; i++)
                if ((uint8_t)(x->pending[i].oseq - iseq) < 128) {
                    x->pending[i].frame[2] |= 0x80;
                    out(x, x->pending[i].frame, x->pending[i].len);
                    x->retransmits++;
                }
        return;
    }
    if (oseq != x->iseq) {
        if ((uint8_t)(x->iseq - oseq) < 128) send_full(x, FT_IAX, ACK, ts, NULL, 0, 0, now);   /* again: our ACK was lost */
        else send_full(x, FT_IAX, VNAK, rel(x, now), NULL, 0, 0, now);                         /* a gap */
        return;
    }
    x->iseq++;
    send_full(x, FT_IAX, ACK, ts, NULL, 0, 0, now);
    switch (type) {
    case FT_IAX: on_iax(x, sub, p, pl, ts, now); break;
    case FT_CONTROL:
        if (sub == CTL_RADIO_KEY || sub == CTL_RADIO_UNKEY) {
            x->peer_keyed = sub == CTL_RADIO_KEY;
            if (x->on_key) x->on_key(x->ctx, x->peer_keyed);
        } else if (sub == CTL_HANGUP || sub == CTL_BUSY || sub == CTL_CONGESTION) {
            x->by_peer = 1;
            close_(x, sub == CTL_HANGUP ? "Node hung up" : sub == CTL_BUSY ? "Node busy" : "Node congested");
        }
        break;
    case FT_VOICE: {
        uint32_t f = subclass_format(sub);
        if (f) x->rx_format = f;
        x->rx_ts_high = ts & 0xFFFF0000u;
        x->rx_last_ts = ts;
        if (pl > 0) { x->voice_in++; if (x->on_voice) x->on_voice(x->ctx, x->rx_format ? x->rx_format : x->format, p, pl); }
        break;
    }
    case FT_TEXT:
        if (x->on_text) x->on_text(x->ctx, (const char *)p, pl);
        break;
    }
}

static void on_mini(struct iax *x, const uint8_t *d, int n, uint32_t now)
{
    int src = get16(d);
    if (!src || !x->dcall || src != x->dcall || n == MINI) return;   /* a meta frame, or not ours */
    x->last_rx = now;
    uint32_t t16 = (uint32_t)get16(d + 2), ts = x->rx_ts_high | t16;
    if ((int32_t)(ts - x->rx_last_ts) < -0x8000) { x->rx_ts_high += 0x10000; ts = x->rx_ts_high | t16; }
    x->rx_last_ts = ts;
    x->voice_in++;
    if (x->on_voice) x->on_voice(x->ctx, x->rx_format ? x->rx_format : x->format, d + MINI, n - MINI);
}

void iax_datagram(struct iax *x, const uint8_t *d, int n, uint32_t now)
{
    if (x->state == IAX_IDLE || x->state == IAX_CLOSED) return;
    if (n < 4) { x->bad_frames++; return; }
    x->frames_in++;
    if (d[0] & 0x80) {
        if (n < FULL) { x->bad_frames++; return; }
        on_full(x, d, n, now);
    } else {
        on_mini(x, d, n, now);
    }
}

/* ---------- the client device ---------- */

enum { A_IDLE, A_LOOKUP, A_CALL, A_UP, A_WAIT, A_REFUSED };

struct as_job {
    struct asnet_cfg cfg;
    int answer;                   /* the pipe's write end, to hand the job back on */
    struct sockaddr_in peer;
    char name[128], err[96];
    int ok, refused;
};

static uint32_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void tell(struct asnet *a, enum net_link link, const char *code, const char *text)
{
    a->link = link;
    if (a->on_link) a->on_link(a->ctx, link, code, text);
}

/* the node's address, and the call's calling name: on its own thread */
static void *job_run(void *arg)
{
    struct as_job *j = arg;
    const struct asnet_cfg *c = &j->cfg;
    char host[256];
    int port = c->port ? c->port : AS_IAX_PORT;
    struct in_addr ip = {0};
    snprintf(host, sizeof host, "%s", c->host);
    if (!host[0]) {
        /* the AllStarLink directory: SRV, then the target's A record */
        uint8_t ans[2048];
        char name[128];
        as_srv_name(c->node, name, sizeof name);
        int n = res_query(name, 1, 33, ans, sizeof ans);
        int r = n > 0 ? as_srv_parse(ans, n, host, sizeof host, &port, &ip) : 0;
        if (r <= 0) {
            snprintf(j->err, sizeof j->err, "Node %s not in the AllStarLink directory", c->node);
            goto done;
        }
    }
    if (!ip.s_addr) {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) { snprintf(j->err, sizeof j->err, "%.60s not found", host); goto done; }
        ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    j->peer.sin_family = AF_INET;
    j->peer.sin_addr = ip;
    j->peer.sin_port = htons((uint16_t)port);
    if (c->app_auth) {
        char body[400], resp[4096], why[96], token[80];
        int len = as_token_request(body, sizeof body, c->callsign, c->password, c->client_id);
        int st = len < 0 ? -1 : as_http_post(c->token_url[0] ? c->token_url : AS_API_URL, body, c->ca_file[0] ? c->ca_file : AS_CA_FILE,
                                             resp, sizeof resp, why, sizeof why);
        if (st < 0) { snprintf(j->err, sizeof j->err, "%s", why); goto done; }
        if (as_token_parse(resp, (int)strlen(resp), token, sizeof token, why, sizeof why) < 0) {
            /* the API answers 200 for a refusal too; 429: asked too often */
            if (st == 429) snprintf(j->err, sizeof j->err, "AllStarLink: too many requests");
            else { snprintf(j->err, sizeof j->err, "%s", why); j->refused = st == 200; }
            goto done;
        }
        char call[24];
        int k = 0;
        for (; c->callsign[k] && k < 23; k++) call[k] = c->callsign[k] >= 'a' && c->callsign[k] <= 'z' ? (char)(c->callsign[k] - 32) : c->callsign[k];
        call[k] = 0;
        snprintf(j->name, sizeof j->name, "%s/%s", token, call);
    } else {
        snprintf(j->name, sizeof j->name, "%s", c->callsign);
    }
    j->ok = 1;
done:;
    ssize_t w;
    do w = write(j->answer, &j, sizeof j); while (w < 0 && errno == EINTR);
    return NULL;
}

static void close_sock(struct asnet *a)
{
    if (a->fd >= 0) close(a->fd);
    a->fd = -1;
}

static void wait_(struct asnet *a, uint32_t now, int ms, const char *code, const char *text)
{
    close_sock(a);
    a->step = A_WAIT;
    a->retry_at = now + (uint32_t)ms;
    tell(a, NET_CONNECTING, code, text);
}

static void fail(struct asnet *a, uint32_t now, const char *code, const char *text)
{
    int ms = 5000;   /* also keeps token requests well under the API's one a second */
    for (int i = 1; i < a->failures && ms < 300000; i++) ms *= 2;
    if (ms > 300000) ms = 300000;
    a->failures++;
    wait_(a, now, ms, code, text);
}

static void begin(struct asnet *a, uint32_t now)
{
    struct as_job *j = calloc(1, sizeof *j);
    pthread_t t;
    pthread_attr_t at;
    if (!j) { fail(a, now, "unreachable", "Out of memory"); return; }
    j->cfg = a->cfg;
    j->answer = a->pipe[1];
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, job_run, j)) { free(j); pthread_attr_destroy(&at); fail(a, now, "unreachable", "Cannot start"); return; }
    pthread_attr_destroy(&at);
    a->job = j;
    a->step = A_LOOKUP;
    tell(a, NET_CONNECTING, NULL, NULL);
}

static void x_send(void *ctx, const uint8_t *d, int len)
{
    struct asnet *a = ctx;
    if (a->fd >= 0 && send(a->fd, d, (size_t)len, MSG_NOSIGNAL) < 0) { /* lost: IAX sends it again */ }
}

static void x_state(void *ctx, enum iax_state st, const char *why)
{
    struct asnet *a = ctx;
    uint32_t now = mono_ms();
    if (st == IAX_UP) {
        a->step = A_UP;
        a->up_since = now;
        a->was_up = 1;
        a->failures = 0;
        a->newkey_sent = 1;
        iax_text(&a->iax, "!NEWKEY1!", now);   /* the handshake, at once */
        tell(a, NET_UP, NULL, NULL);
    } else if (st == IAX_CLOSED && (a->step == A_CALL || a->step == A_UP)) {
        /* the node ended it: not called again until asked (Reconnect). The network lost it: a call
         * that held for a while is made again soon; one that never came up backs off */
        int held = a->was_up && now - a->up_since > 10000;
        a->was_up = 0;
        a->node_keyed_at = 0;
        a->tx_keyed = 0;
        if (a->iax.by_peer) {
            close_sock(a);
            a->step = A_REFUSED;
            tell(a, NET_DOWN, strstr(why, "Refused") ? "login_refused" : "allstar.hangup", why);
        } else if (held) { a->failures = 0; wait_(a, now, 2000, "link_lost", why[0] ? why : "Link lost"); }
        else fail(a, now, strstr(why, "Refused") ? "login_refused" : "unreachable", why[0] ? why : "No answer from node");
    }
}

static void x_voice(void *ctx, uint32_t format, const uint8_t *d, int len)
{
    struct asnet *a = ctx;
    int16_t pcm[AS_FRAME * 2];
    if (len > AS_FRAME * 2) len = AS_FRAME * 2;
    for (int i = 0; i < len; i++) pcm[i] = format == AS_FMT_ALAW ? as_unalaw(d[i]) : as_unulaw(d[i]);
    if (a->on_audio && (format == AS_FMT_ULAW || format == AS_FMT_ALAW)) a->on_audio(a->ctx, pcm, len);
}

static void x_key(void *ctx, int keyed)
{
    struct asnet *a = ctx;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    a->node_keyed_at = keyed ? ts.tv_sec * 1000000LL + ts.tv_nsec / 1000 : 0;
}

static void x_text(void *ctx, const char *t, int len)
{
    struct asnet *a = ctx;
    char s[256];
    uint32_t now = mono_ms();
    switch (as_text_kind(t, len)) {
    case AS_TEXT_NEWKEY1:
        /* answered, the node sends voice only while it transmits to us (app_rpt gives two seconds) */
        if (a->newkey_sent < 2) { a->newkey_sent++; iax_text(&a->iax, "!NEWKEY1!", now); }
        return;
    case AS_TEXT_LINKS:
        snprintf(a->links, sizeof a->links, "%.*s", len - 2 > 0 ? len - 2 : 0, t + 2);
        return;
    default:
        snprintf(s, sizeof s, "%.*s", len, t);
        if (a->on_text) a->on_text(a->ctx, s);
    }
}

void asnet_init(struct asnet *a)
{
    memset(a, 0, sizeof *a);
    a->fd = -1;
    if (pipe2(a->pipe, O_CLOEXEC | O_NONBLOCK) < 0) a->pipe[0] = a->pipe[1] = -1;
    a->iax.send = x_send;
    a->iax.on_state = x_state;
    a->iax.on_voice = x_voice;
    a->iax.on_key = x_key;
    a->iax.on_text = x_text;
    a->iax.ctx = a;
    a->next_call = (uint16_t)(1 + (time(NULL) & 0x3FFF));
}

void asnet_start(struct asnet *a, const struct asnet_cfg *cfg, long long now_us)
{
    uint32_t now = (uint32_t)(now_us / 1000);
    asnet_stop(a);
    a->cfg = *cfg;
    if (!a->cfg.port) a->cfg.port = AS_IAX_PORT;
    if (!a->cfg.iax_user[0]) snprintf(a->cfg.iax_user, sizeof a->cfg.iax_user, "allstar-public");
    if (a->cfg.app_auth && !a->cfg.iax_secret[0]) snprintf(a->cfg.iax_secret, sizeof a->cfg.iax_secret, "allstar");
    a->failures = 0;
    if (!as_node_ok(cfg->node)) { a->step = A_REFUSED; tell(a, NET_DOWN, "allstar.no_node", "No node to connect to"); return; }
    if (cfg->app_auth && (!as_callsign_ok(cfg->callsign) || !cfg->password[0])) {
        a->step = A_REFUSED;
        tell(a, NET_DOWN, "login_refused", "No AllStarLink callsign or password");
        return;
    }
    if (cfg->app_auth && !as_uuid_ok(cfg->client_id)) { a->step = A_REFUSED; tell(a, NET_DOWN, "login_refused", "No client id"); return; }
    if (a->pipe[0] < 0) { a->step = A_REFUSED; tell(a, NET_DOWN, "unreachable", "Cannot start"); return; }
    begin(a, now);
}

void asnet_stop(struct asnet *a)
{
    uint32_t now = mono_ms();
    if (a->step == A_UP || a->step == A_CALL) {
        if (a->tx_keyed) iax_key(&a->iax, 0, now);
        a->step = A_IDLE;   /* first: the hangup's state change is not a failure */
        iax_hangup(&a->iax, now);
    }
    a->iax.state = IAX_IDLE;
    close_sock(a);
    a->job = NULL;   /* a job still running is dropped when it comes back */
    a->step = A_IDLE;
    a->tx_keyed = 0;
    a->was_up = 0;
    a->node_keyed_at = 0;
    if (a->link != NET_DOWN) tell(a, NET_DOWN, NULL, NULL);
}

int asnet_poll(const struct asnet *a, struct pollfd *p)
{
    int k = 0;
    if (a->pipe[0] >= 0) p[k++] = (struct pollfd){a->pipe[0], POLLIN, 0};
    if (a->fd >= 0) p[k++] = (struct pollfd){a->fd, POLLIN, 0};
    return k;
}

static void job_done(struct asnet *a, struct as_job *j, uint32_t now)
{
    if (j != a->job || a->step != A_LOOKUP) { free(j); return; }   /* from before a stop or a new start */
    a->job = NULL;
    if (!j->ok) {
        if (j->refused) { a->step = A_REFUSED; tell(a, NET_DOWN, "login_refused", j->err); }
        else fail(a, now, "unreachable", j->err);
        free(j);
        return;
    }
    a->fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (a->fd < 0 || connect(a->fd, (struct sockaddr *)&j->peer, sizeof j->peer) < 0) {
        free(j);
        fail(a, now, "unreachable", "No route to node");
        return;
    }
    struct iax_cfg c;
    memset(&c, 0, sizeof c);
    snprintf(c.username, sizeof c.username, "%s", a->cfg.iax_user);
    snprintf(c.secret, sizeof c.secret, "%s", a->cfg.iax_secret);
    snprintf(c.calling_name, sizeof c.calling_name, "%s", j->name);
    snprintf(c.calling_number, sizeof c.calling_number, "%s", a->cfg.node);
    c.format = AS_FMT_ULAW;
    free(j);
    a->step = A_CALL;
    a->next_call = (uint16_t)(a->next_call % 32767 + 1);
    iax_connect(&a->iax, &c, a->next_call, now);
}

void asnet_events(struct asnet *a, const struct pollfd *p, int count, long long now_us)
{
    uint32_t now = (uint32_t)(now_us / 1000);
    for (int i = 0; i < count; i++) {
        if (!p[i].revents) continue;
        if (p[i].fd == a->pipe[0]) {
            struct as_job *j;
            while (read(a->pipe[0], &j, sizeof j) == (ssize_t)sizeof j) job_done(a, j, now);
        } else if (p[i].fd == a->fd && a->fd >= 0) {
            uint8_t b[1500];
            ssize_t r;
            while (a->fd >= 0 && (r = recv(a->fd, b, sizeof b, 0)) > 0) iax_datagram(&a->iax, b, (int)r, now);
        }
    }
}

void asnet_tick(struct asnet *a, long long now_us)
{
    uint32_t now = (uint32_t)(now_us / 1000);
    if (a->step == A_CALL || a->step == A_UP) iax_poll(&a->iax, now);
    if (a->step == A_WAIT && (int32_t)(now - a->retry_at) >= 0) begin(a, now);
}

int asnet_send(struct asnet *a, const int16_t pcm[AS_FRAME], long long now_us)
{
    uint32_t now = (uint32_t)(now_us / 1000);
    uint8_t g[AS_FRAME];
    if (a->step != A_UP) return -1;
    if (!a->tx_keyed) { a->tx_keyed = 1; iax_key(&a->iax, 1, now); }
    for (int i = 0; i < AS_FRAME; i++) g[i] = a->iax.format == AS_FMT_ALAW ? as_alaw(pcm[i]) : as_ulaw(pcm[i]);
    return iax_voice(&a->iax, g, AS_FRAME, now);
}

void asnet_unkey(struct asnet *a, long long now_us)
{
    if (!a->tx_keyed) return;
    a->tx_keyed = 0;
    iax_key(&a->iax, 0, (uint32_t)(now_us / 1000));
}
