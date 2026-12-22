// SPDX-License-Identifier: AGPL-3.0-or-later
/* onvif: see onvif.h. Written against the ONVIF Core and Event Service
 * specifications and what Reolink cameras answer (the replies the tests'
 * stand-in camera gives are theirs, cut down). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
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
#include "onvif.h"

#define REPLY_MAX (128 * 1024)
#define SUB_TERM_S 120            /* the subscription lasts this long unless renewed */
#define RENEW_S 60                /* renewed this often */
#define CONNECT_S 5

struct onvif_cam {
    char host[128], port[8], user[64], pass[64];
    char where[160];
    char event_path[192];         /* the event service, from GetServices */
    char sub_path[256];           /* the subscription's manager, from CreatePullPointSubscription; "" for none */
    char sub_url[384];            /* its address as the camera gave it, for the WS-Addressing To */
    long long offset;             /* the camera's clock less ours, in seconds */
    time_t renew_at;
    pthread_mutex_t mu;
    int fd;                       /* the connection in use, for onvif_abort */
    int aborted;
    char *reply;
};

/* ---------- SHA-1 (FIPS 180-4) and base64, for the login digest ---------- */

static uint32_t rol(uint32_t x, int n) { return x << n | x >> (32 - n); }

static void sha1_block(uint32_t h[5], const unsigned char *p)
{
    uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
        else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
        else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
        else f = b ^ c ^ d, k = 0xCA62C1D6;
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d, d = c, c = rol(b, 30), b = a, a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
}

void onvif_sha1(const unsigned char *data, size_t n, unsigned char out[20])
{
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    unsigned char b[64];
    size_t i = 0;
    for (; i + 64 <= n; i += 64) sha1_block(h, data + i);
    size_t r = n - i;
    memcpy(b, data + i, r);
    b[r++] = 0x80;
    if (r > 56) { memset(b + r, 0, 64 - r); sha1_block(h, b); r = 0; }
    memset(b + r, 0, 56 - r);
    unsigned long long bits = (unsigned long long)n * 8;
    for (int k = 0; k < 8; k++) b[63 - k] = (unsigned char)(bits >> (8 * k));
    sha1_block(h, b);
    for (int k = 0; k < 20; k++) out[k] = (unsigned char)(h[k / 4] >> (24 - 8 * (k % 4)));
}

static void base64(const unsigned char *in, size_t n, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = t[v >> 18 & 63];
        out[o++] = t[v >> 12 & 63];
        out[o++] = i + 1 < n ? t[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[o] = 0;
}

/* PasswordDigest = Base64(SHA-1(nonce + created + password)), WS-Security UsernameToken Profile 1.0 */
void onvif_digest(const unsigned char *nonce, size_t nn, const char *created, const char *password, char out[29])
{
    unsigned char b[256], h[20];
    size_t cl = strlen(created), pl = strlen(password);
    if (nn + cl + pl > sizeof b) { out[0] = 0; return; }
    memcpy(b, nonce, nn);
    memcpy(b + nn, created, cl);
    memcpy(b + nn + cl, password, pl);
    onvif_sha1(b, nn + cl + pl, h);
    base64(h, 20, out);
}

/* ---------- finding things in the XML ---------- */

/* The next element whose name, without its prefix, is local: its '<'; NULL if none before e. */
static const char *tag(const char *p, const char *e, const char *local)
{
    size_t ll = strlen(local);
    for (; p && p < e; p++) {
        p = memchr(p, '<', (size_t)(e - p));
        if (!p) return NULL;
        const char *n = p + 1;
        if (*n == '/' || *n == '?' || *n == '!') continue;
        const char *ne = n;
        while (ne < e && *ne != ' ' && *ne != '>' && *ne != '/' && *ne != '\t' && *ne != '\n' && *ne != '\r') ne++;
        const char *colon = memchr(n, ':', (size_t)(ne - n));
        const char *ln = colon ? colon + 1 : n;
        if ((size_t)(ne - ln) == ll && !memcmp(ln, local, ll)) return p;
    }
    return NULL;
}

/* the text between an element's start tag and the next '<' */
static int text_of(const char *t, const char *e, char *out, size_t n)
{
    const char *gt = t ? memchr(t, '>', (size_t)(e - t)) : NULL;
    if (!gt || gt[-1] == '/') { if (n) out[0] = 0; return -1; }
    const char *lt = memchr(gt, '<', (size_t)(e - gt));
    if (!lt) lt = e;
    size_t len = (size_t)(lt - gt - 1);
    while (len && (gt[1] == ' ' || gt[1] == '\n' || gt[1] == '\r' || gt[1] == '\t')) gt++, len--;
    while (len && (gt[len] == ' ' || gt[len] == '\n' || gt[len] == '\r' || gt[len] == '\t')) len--;
    snprintf(out, n, "%.*s", (int)len, gt + 1);
    return 0;
}

/* an attribute's value in a start tag */
static int attr_of(const char *t, const char *e, const char *name, char *out, size_t n)
{
    const char *gt = memchr(t, '>', (size_t)(e - t));
    size_t nl = strlen(name);
    if (!gt) return -1;
    for (const char *p = t + 1; p + nl + 2 < gt; p++) {   /* from after the <: p[-1] is then in the tag */
        if ((p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n') && !memcmp(p, name, nl) && p[nl] == '=' && (p[nl + 1] == '"' || p[nl + 1] == '\'')) {
            const char *v = p + nl + 2, *q = memchr(v, p[nl + 1], (size_t)(gt - v));
            if (!q) return -1;
            snprintf(out, n, "%.*s", (int)(q - v), v);
            return 0;
        }
    }
    return -1;
}

void onvif_kind(const char *topic, char *out, size_t n)
{
    static const char *const names[][2] = {
        {"Visitor", "visitor"}, {"PeopleDetect", "people"}, {"VehicleDetect", "vehicle"}, {"DogCatDetect", "animal"},
        {"FaceDetect", "face"}, {"Package", "package"}, {"Motion", "motion"}, {"MotionAlarm", "motion"},
    };
    const char *last = strrchr(topic, '/');
    last = last ? last + 1 : topic;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(last, names[i][0])) { snprintf(out, n, "%s", names[i][1]); return; }
    size_t k = 0;
    for (; last[k] && k + 1 < n; k++) out[k] = (char)(last[k] >= 'A' && last[k] <= 'Z' ? last[k] + 32 : last[k]);
    if (n) out[k] = 0;
}

/* Each NotificationMessage: its topic, and its state if it changed. A first report of a
 * state (PropertyOperation "Initialized") is not a change. */
int onvif_parse_events(const char *xml, struct onvif_event *ev, int max)
{
    const char *e = xml + strlen(xml), *p = xml;
    int n = 0;
    while (n < max && (p = tag(p, e, "NotificationMessage"))) {
        const char *next = tag(p + 1, e, "NotificationMessage");
        const char *end = next ? next : e;
        char topic[160], op[24] = "", value[16] = "";
        if (text_of(tag(p, end, "Topic"), end, topic, sizeof topic) < 0) { p = end; continue; }
        for (const char *m = tag(p, end, "Message"); m; m = tag(m + 1, end, "Message"))
            if (attr_of(m, end, "PropertyOperation", op, sizeof op) == 0) break;
        const char *data = tag(p, end, "Data");
        const char *item = data ? tag(data, end, "SimpleItem") : NULL;
        if (item) attr_of(item, end, "Value", value, sizeof value);
        p = end;
        if (!strcmp(op, "Initialized") || !value[0]) continue;
        onvif_kind(strchr(topic, ':') ? strchr(topic, ':') + 1 : topic, ev[n].kind, sizeof ev[n].kind);
        ev[n].on = !strcmp(value, "true") || !strcmp(value, "1");
        n++;
    }
    return n;
}

long long onvif_parse_time(const char *xml)
{
    const char *e = xml + strlen(xml), *u = tag(xml, e, "UTCDateTime");
    if (!u) return -1;
    const char *ue = tag(u + 1, e, "LocalDateTime");
    if (!ue) ue = e;
    const char *names[6] = {"Year", "Month", "Day", "Hour", "Minute", "Second"};
    int v[6];
    for (int i = 0; i < 6; i++) {
        char b[16];
        if (text_of(tag(u, ue, names[i]), ue, b, sizeof b) < 0) return -1;
        v[i] = atoi(b);
    }
    struct tm tm = {0};
    tm.tm_year = v[0] - 1900, tm.tm_mon = v[1] - 1, tm.tm_mday = v[2];
    tm.tm_hour = v[3], tm.tm_min = v[4], tm.tm_sec = v[5];
    return (long long)timegm(&tm);
}

/* ---------- the address ---------- */

static void pct_decode(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        int hi, lo;
        if (*p == '%' && p[1] && p[2] && sscanf(p + 1, "%1x%1x", &hi, &lo) == 2) { *o++ = (char)(hi * 16 + lo); p += 2; }
        else *o++ = *p;
    }
    *o = 0;
}

onvif_cam *onvif_new(const char *url)
{
    if (strncmp(url, "http://", 7)) return NULL;
    onvif_cam *c = calloc(1, sizeof *c);
    if (!c || !(c->reply = malloc(REPLY_MAX))) { free(c); return NULL; }
    pthread_mutex_init(&c->mu, NULL);
    c->fd = -1;
    const char *h = url + 7, *end = h + strcspn(h, "/?");
    const char *at = memrchr(h, '@', (size_t)(end - h));
    if (at) {
        const char *colon = memchr(h, ':', (size_t)(at - h));
        snprintf(c->user, sizeof c->user, "%.*s", (int)((colon ? colon : at) - h), h);
        if (colon) snprintf(c->pass, sizeof c->pass, "%.*s", (int)(at - colon - 1), colon + 1);
        pct_decode(c->user);
        pct_decode(c->pass);
        h = at + 1;
    }
    const char *pc = memchr(h, ':', (size_t)(end - h));
    snprintf(c->host, sizeof c->host, "%.*s", (int)((pc ? pc : end) - h), h);
    snprintf(c->port, sizeof c->port, "%.*s", pc ? (int)(end - pc - 1) : 2, pc ? pc + 1 : "80");
    snprintf(c->where, sizeof c->where, "%s:%s", c->host, c->port);
    snprintf(c->event_path, sizeof c->event_path, "/onvif/event_service");
    return c;
}

void onvif_free(onvif_cam *c)
{
    if (!c) return;
    pthread_mutex_destroy(&c->mu);
    free(c->reply);
    free(c);
}

const char *onvif_where(const onvif_cam *c) { return c->where; }

/* ---------- HTTP and SOAP ---------- */

void onvif_abort(onvif_cam *c)
{
    pthread_mutex_lock(&c->mu);
    c->aborted = 1;
    if (c->fd >= 0) shutdown(c->fd, SHUT_RDWR);
    pthread_mutex_unlock(&c->mu);
}

static int dial(onvif_cam *c, int timeout_s, char *err, size_t errn)
{
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(c->host, c->port, &hints, &res) || !res) { snprintf(err, errn, "%s not found", c->host); return -1; }
    int fd = socket(res->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { freeaddrinfo(res); snprintf(err, errn, "No socket"); return -1; }
    int r = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if (r < 0 && errno == EINPROGRESS) {
        struct pollfd pf = {fd, POLLOUT, 0};
        int so = 0;
        socklen_t sl = sizeof so;
        if (poll(&pf, 1, CONNECT_S * 1000) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &sl) == 0 && !so) r = 0;
        else errno = so ? so : ETIMEDOUT;
    }
    if (r < 0) { snprintf(err, errn, "Cannot reach %s", c->where); close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    struct timeval tv = {timeout_s, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    pthread_mutex_lock(&c->mu);
    if (c->aborted) { pthread_mutex_unlock(&c->mu); close(fd); snprintf(err, errn, "Stopped"); return -1; }
    c->fd = fd;
    pthread_mutex_unlock(&c->mu);
    return fd;
}

/* chunked transfer coding, undone in place */
static size_t dechunk(char *b, size_t n)
{
    size_t in = 0, out = 0;
    while (in < n) {
        char *endp;
        unsigned long sz = strtoul(b + in, &endp, 16);
        char *nl = memchr(b + in, '\n', n - in);
        if (!nl || endp == b + in) break;
        in = (size_t)(nl - b) + 1;
        if (!sz || in + sz > n) break;
        memmove(b + out, b + in, sz);
        out += sz;
        in += sz;
        if (in < n && b[in] == '\r') in++;
        if (in < n && b[in] == '\n') in++;
    }
    b[out] = 0;
    return out;
}

/* POST a SOAP envelope to path: the HTTP status and c->reply holding the body, or -1 with err */
static int soap(onvif_cam *c, const char *path, const char *header, const char *body, int timeout_s, char *err, size_t errn)
{
    size_t cap = strlen(header) + strlen(body) + 1024;
    char *env = malloc(cap), *req = malloc(cap + 512);
    int status = -1, fd = -1;
    if (!env || !req) { snprintf(err, errn, "Out of memory"); goto done; }
    int el = snprintf(env, cap,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?><s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" "
        "xmlns:a=\"http://www.w3.org/2005/08/addressing\"><s:Header>%s</s:Header><s:Body>%s</s:Body></s:Envelope>", header, body);
    int rl = snprintf(req, cap + 512, "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/soap+xml; charset=utf-8\r\n"
                      "Content-Length: %d\r\nConnection: close\r\n\r\n%s", path, c->where, el, env);
    if ((fd = dial(c, timeout_s, err, errn)) < 0) goto done;
    for (int at = 0; at < rl;) {
        ssize_t k = send(fd, req + at, (size_t)(rl - at), MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { snprintf(err, errn, "Cannot send to %s", c->where); goto done; }
        at += (int)k;
    }
    size_t got = 0;
    for (;;) {
        ssize_t k = recv(fd, c->reply + got, REPLY_MAX - 1 - got, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) { snprintf(err, errn, errno == EAGAIN || errno == EWOULDBLOCK ? "%s did not answer" : "Cut off", c->where); goto done; }
        if (k == 0 || got + (size_t)k >= REPLY_MAX - 1) { got += (size_t)(k > 0 ? k : 0); break; }
        got += (size_t)k;
    }
    c->reply[got] = 0;
    char *he = strstr(c->reply, "\r\n\r\n");
    if (got < 12 || strncmp(c->reply, "HTTP/1.", 7) || !he || sscanf(c->reply + 9, "%d", &status) != 1) {
        snprintf(err, errn, "%s: not an ONVIF answer", c->where);
        status = -1;
        goto done;
    }
    *he = 0;
    for (char *p = c->reply; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    int chunked = strstr(c->reply, "\ntransfer-encoding: chunked") != NULL;
    size_t bl = got - (size_t)(he + 4 - c->reply);
    memmove(c->reply, he + 4, bl);
    c->reply[bl] = 0;
    if (chunked) dechunk(c->reply, bl);
    if (status == 401) snprintf(err, errn, "%s refused the login", c->where);
    else if (status != 200) {
        char why[96] = "";
        const char *e = c->reply + strlen(c->reply);
        text_of(tag(c->reply, e, "Text"), e, why, sizeof why);
        snprintf(err, errn, "%s: %d %s", c->where, status, why);
    }
done:
    if (fd >= 0) {
        pthread_mutex_lock(&c->mu);
        c->fd = -1;
        pthread_mutex_unlock(&c->mu);
        close(fd);
    }
    free(env);
    free(req);
    return status;
}

/* the login, with the time as the camera has it */
static void security(onvif_cam *c, char *out, size_t n)
{
    unsigned char nonce[16];
    char created[32], digest[29], n64[32];
    FILE *r = fopen("/dev/urandom", "rb");
    if (!r || fread(nonce, 1, sizeof nonce, r) != sizeof nonce)
        for (size_t i = 0; i < sizeof nonce; i++) nonce[i] = (unsigned char)(rand() >> 7);
    if (r) fclose(r);
    time_t t = time(NULL) + (time_t)c->offset;
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(created, sizeof created, "%Y-%m-%dT%H:%M:%SZ", &tm);
    onvif_digest(nonce, sizeof nonce, created, c->pass, digest);
    base64(nonce, sizeof nonce, n64);
    snprintf(out, n,
        "<wsse:Security xmlns:wsse=\"http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd\" "
        "xmlns:wsu=\"http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-utility-1.0.xsd\"><wsse:UsernameToken>"
        "<wsse:Username>%s</wsse:Username><wsse:Password Type=\"http://docs.oasis-open.org/wss/2004/01/"
        "oasis-200401-wss-username-token-profile-1.0#PasswordDigest\">%s</wsse:Password><wsse:Nonce EncodingType=\""
        "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-soap-message-security-1.0#Base64Binary\">%s</wsse:Nonce>"
        "<wsu:Created>%s</wsu:Created></wsse:UsernameToken></wsse:Security>", c->user, digest, n64, created);
}

/* the path and query of an address the camera gave: always asked of the host we know, as a
 * camera may name itself by an address the phone cannot reach */
static void path_of(const char *url, char *out, size_t n)
{
    const char *p = strncmp(url, "http://", 7) ? url : url + 7;
    p += strcspn(p, "/");
    snprintf(out, n, "%s", *p ? p : "/");
}

static int to_subscription(onvif_cam *c, const char *action, const char *body, int timeout_s, char *err, size_t errn)
{
    char hdr[2048], sec[1400];
    security(c, sec, sizeof sec);
    snprintf(hdr, sizeof hdr, "<a:To s:mustUnderstand=\"1\">%s</a:To><a:Action s:mustUnderstand=\"1\">%s</a:Action>%s", c->sub_url, action, sec);
    return soap(c, c->sub_path, hdr, body, timeout_s, err, errn);
}

int onvif_subscribe(onvif_cam *c, char *err, size_t errn)
{
    char sec[1400];
    c->sub_path[0] = 0;
    /* its clock (asked without a login, which it may refuse with a wrong one) */
    if (soap(c, "/onvif/device_service", "", "<GetSystemDateAndTime xmlns=\"http://www.onvif.org/ver10/device/wsdl\"/>",
             CONNECT_S, err, errn) == 200) {
        long long t = onvif_parse_time(c->reply);
        if (t > 0) c->offset = t - (long long)time(NULL);
    } else if (strstr(err, "not found") || strstr(err, "Cannot reach") || strstr(err, "Stopped")) {
        return -1;
    }
    /* where its events are */
    if (soap(c, "/onvif/device_service", "", "<GetServices xmlns=\"http://www.onvif.org/ver10/device/wsdl\"><IncludeCapability>false"
             "</IncludeCapability></GetServices>", CONNECT_S, err, errn) == 200) {
        const char *e = c->reply + strlen(c->reply);
        for (const char *s = tag(c->reply, e, "Service"); s; s = tag(s + 1, e, "Service")) {
            char ns[96], xaddr[256];
            const char *next = tag(s + 1, e, "Service");
            if (text_of(tag(s, next ? next : e, "Namespace"), e, ns, sizeof ns) == 0 && !strcmp(ns, "http://www.onvif.org/ver10/events/wsdl") &&
                text_of(tag(s, next ? next : e, "XAddr"), e, xaddr, sizeof xaddr) == 0) {
                path_of(xaddr, c->event_path, sizeof c->event_path);
                break;
            }
        }
    }
    security(c, sec, sizeof sec);
    int st = soap(c, c->event_path, sec, "<CreatePullPointSubscription xmlns=\"http://www.onvif.org/ver10/events/wsdl\">"
                  "<InitialTerminationTime>PT120S</InitialTerminationTime></CreatePullPointSubscription>", CONNECT_S, err, errn);
    if (st != 200) return -1;
    const char *e = c->reply + strlen(c->reply);
    char addr[384];
    if (text_of(tag(tag(c->reply, e, "SubscriptionReference"), e, "Address"), e, addr, sizeof addr) < 0 || !addr[0]) {
        snprintf(err, errn, "%s: no subscription in its answer", c->where);
        return -1;
    }
    snprintf(c->sub_url, sizeof c->sub_url, "%s", addr);
    path_of(addr, c->sub_path, sizeof c->sub_path);
    c->renew_at = time(NULL) + RENEW_S;
    return 0;
}

int onvif_pull(onvif_cam *c, int timeout_s, struct onvif_event *ev, int max, char *err, size_t errn)
{
    char body[256];
    if (!c->sub_path[0]) { snprintf(err, errn, "Not subscribed"); return -1; }
    if (time(NULL) >= c->renew_at) {
        if (to_subscription(c, "http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/RenewRequest",
                            "<Renew xmlns=\"http://docs.oasis-open.org/wsn/b-2\"><TerminationTime>PT120S</TerminationTime></Renew>",
                            CONNECT_S, err, errn) != 200)
            return -1;
        c->renew_at = time(NULL) + RENEW_S;
    }
    snprintf(body, sizeof body, "<PullMessages xmlns=\"http://www.onvif.org/ver10/events/wsdl\"><Timeout>PT%dS</Timeout>"
             "<MessageLimit>%d</MessageLimit></PullMessages>", timeout_s, max);
    if (to_subscription(c, "http://www.onvif.org/ver10/events/wsdl/PullPointSubscription/PullMessagesRequest", body,
                        timeout_s + 10, err, errn) != 200)
        return -1;
    if (!strstr(c->reply, "PullMessagesResponse")) { snprintf(err, errn, "%s: not an answer to PullMessages", c->where); return -1; }
    return onvif_parse_events(c->reply, ev, max);
}

void onvif_unsubscribe(onvif_cam *c)
{
    char err[96];
    if (!c->sub_path[0]) return;
    pthread_mutex_lock(&c->mu);
    c->aborted = 0;   /* this one is let through */
    pthread_mutex_unlock(&c->mu);
    to_subscription(c, "http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/UnsubscribeRequest",
                    "<Unsubscribe xmlns=\"http://docs.oasis-open.org/wsn/b-2\"/>", 1, err, sizeof err);
    c->sub_path[0] = 0;
}

/* ---------- what a camera has, for discovery ---------- */

/* &amp; and the like, undone in place */
static void unentity(char *s)
{
    static const char *const ent[][2] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
    char *o = s;
    while (*s) {
        size_t k = 0;
        for (; k < sizeof ent / sizeof ent[0]; k++)
            if (!strncmp(s, ent[k][0], strlen(ent[k][0]))) break;
        if (k < sizeof ent / sizeof ent[0]) { *o++ = ent[k][1][0]; s += strlen(ent[k][0]); }
        else *o++ = *s++;
    }
    *o = 0;
}

int onvif_hello(onvif_cam *c, char *err, size_t errn)
{
    if (soap(c, "/onvif/device_service", "", "<GetSystemDateAndTime xmlns=\"http://www.onvif.org/ver10/device/wsdl\"/>",
             CONNECT_S, err, errn) != 200)
        return -1;
    long long t = onvif_parse_time(c->reply);
    if (t <= 0) { snprintf(err, errn, "%s: not an ONVIF answer", c->where); return -1; }
    c->offset = t - (long long)time(NULL);
    return 0;
}

/* The H.264 profile for the whole screen: the smallest at least 320 wide (a sub stream), else
 * the biggest there is. 0 with its token and size, or -1 if there is none. */
int onvif_parse_profiles(const char *xml, char *token, size_t tn, int *w, int *h)
{
    const char *e = xml + strlen(xml);
    int best = -1, bw = 0, bh = 0;
    char bt[64] = "";
    for (const char *p = tag(xml, e, "Profiles"); p; ) {
        const char *next = tag(p + 1, e, "Profiles"), *end = next ? next : e;
        char tok[64], enc[16], ws[16], hs[16];
        const char *v = tag(p, end, "VideoEncoderConfiguration");
        if (attr_of(p, end, "token", tok, sizeof tok) == 0 && v && text_of(tag(v, end, "Encoding"), end, enc, sizeof enc) == 0 &&
            !strcasecmp(enc, "H264") && text_of(tag(v, end, "Width"), end, ws, sizeof ws) == 0 &&
            text_of(tag(v, end, "Height"), end, hs, sizeof hs) == 0) {
            int pw = atoi(ws), ph = atoi(hs);
            /* a better one: any at least 320 wide beats one under; among those, smaller wins; under, bigger */
            int better = best < 0 || (pw >= 320 && (bw < 320 || pw < bw)) || (pw < 320 && bw < 320 && pw > bw);
            if (better) { best = 1; bw = pw; bh = ph; snprintf(bt, sizeof bt, "%s", tok); }
        }
        p = next;
    }
    if (best < 0) return -1;
    snprintf(token, tn, "%s", bt);
    *w = bw, *h = bh;
    return 0;
}

static int uri_of(onvif_cam *c, char *out, size_t n)
{
    const char *e = c->reply + strlen(c->reply);
    if (text_of(tag(c->reply, e, "Uri"), e, out, n) < 0 || !out[0]) return -1;
    unentity(out);
    return 0;
}

int onvif_media(onvif_cam *c, struct onvif_media *m, char *err, size_t errn)
{
    char sec[1400], media[192] = "/onvif/media_service", body[512], token[64];
    memset(m, 0, sizeof *m);
    if (onvif_hello(c, err, errn) < 0) return -1;
    security(c, sec, sizeof sec);
    if (soap(c, "/onvif/device_service", sec, "<GetDeviceInformation xmlns=\"http://www.onvif.org/ver10/device/wsdl\"/>",
             CONNECT_S, err, errn) != 200)
        return -1;
    const char *e = c->reply + strlen(c->reply);
    text_of(tag(c->reply, e, "Manufacturer"), e, m->maker, sizeof m->maker);
    text_of(tag(c->reply, e, "Model"), e, m->model, sizeof m->model);
    if (soap(c, "/onvif/device_service", "", "<GetServices xmlns=\"http://www.onvif.org/ver10/device/wsdl\"><IncludeCapability>false"
             "</IncludeCapability></GetServices>", CONNECT_S, err, errn) == 200) {
        e = c->reply + strlen(c->reply);
        for (const char *s = tag(c->reply, e, "Service"); s; s = tag(s + 1, e, "Service")) {
            char ns[96], xaddr[256];
            const char *next = tag(s + 1, e, "Service"), *se = next ? next : e;
            if (text_of(tag(s, se, "Namespace"), se, ns, sizeof ns) < 0 || text_of(tag(s, se, "XAddr"), se, xaddr, sizeof xaddr) < 0) continue;
            if (!strcmp(ns, "http://www.onvif.org/ver10/media/wsdl")) path_of(xaddr, media, sizeof media);
            if (!strcmp(ns, "http://www.onvif.org/ver10/events/wsdl")) { path_of(xaddr, c->event_path, sizeof c->event_path); m->events = 1; }
        }
    }
    security(c, sec, sizeof sec);
    if (soap(c, media, sec, "<GetProfiles xmlns=\"http://www.onvif.org/ver10/media/wsdl\"/>", CONNECT_S, err, errn) != 200) return -1;
    if (onvif_parse_profiles(c->reply, token, sizeof token, &m->width, &m->height) < 0) {
        snprintf(err, errn, "%s: no H.264 stream", c->where);
        return -1;
    }
    security(c, sec, sizeof sec);
    snprintf(body, sizeof body, "<GetStreamUri xmlns=\"http://www.onvif.org/ver10/media/wsdl\"><StreamSetup>"
             "<Stream xmlns=\"http://www.onvif.org/ver10/schema\">RTP-Unicast</Stream><Transport xmlns=\"http://www.onvif.org/ver10/schema\">"
             "<Protocol>RTSP</Protocol></Transport></StreamSetup><ProfileToken>%s</ProfileToken></GetStreamUri>", token);
    if (soap(c, media, sec, body, CONNECT_S, err, errn) == 200) uri_of(c, m->stream, sizeof m->stream);
    security(c, sec, sizeof sec);
    snprintf(body, sizeof body, "<GetSnapshotUri xmlns=\"http://www.onvif.org/ver10/media/wsdl\"><ProfileToken>%s</ProfileToken>"
             "</GetSnapshotUri>", token);
    if (soap(c, media, sec, body, CONNECT_S, err, errn) == 200) uri_of(c, m->snapshot, sizeof m->snapshot);
    err[0] = 0;
    return 0;
}
