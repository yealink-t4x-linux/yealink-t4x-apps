/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * http: one request at a time, GET or POST, for the directory and for the
 * receiver's /connection answer. http://, https:// through the firmware's
 * TLS helper (t48_tls_wrap, app API 12), and file:// for the simulator's
 * tests. The answer may be sized by Content-Length, chunked, or ended by the
 * close.
 *
 * The helper checks the server against the phone's own CA store; one that
 * cannot be checked is refused, never trusted for having answered.
 */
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
#include <time.h>
#include <unistd.h>
#include "sdr.h"
#include "t48.h"


#define BODY_MAX (8 << 20)      /* a bigger answer is refused, not buffered */
#define CONNECT_MS 5000
#define TLS_MS 8000
#define IO_MS 8000

static char agent[64] = UBER_UA;

/* http.c's own, for net.c: the session's name in the receiver's log. */

void http_ua(const char *ua)
{
    if (ua && *ua) snprintf(agent, sizeof agent, "%s", ua);
}

const char *http_agent(void) { return agent; }

typedef struct http_url {
    char scheme;                /* 'h' http, 's' https, 'f' file */
    char host[128];
    char port[8];
    char path[1024];            /* the request target, or the file's path */
} http_url;

typedef struct conn {
    int fd;
    int tls;                    /* fd is the firmware's TLS helper's plain socket (https://) */
    unsigned char *body;
    size_t cap;
    unsigned char in[16384];
    size_t in_pos, in_have;
} conn;

/* ---------- time and waiting ---------- */

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* 0 when fd is ready for ev, -1 when the deadline passes first. */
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

/* ---------- the address ---------- */

static int parse_url(const char *addr, http_url *u)
{
    const char *p;
    memset(u, 0, sizeof *u);
    if (!strncasecmp(addr, "http://", 7)) {
        u->scheme = 'h';
        p = addr + 7;
        snprintf(u->port, sizeof u->port, "80");
    } else if (!strncasecmp(addr, "https://", 8)) {
        u->scheme = 's';
        p = addr + 8;
        snprintf(u->port, sizeof u->port, "443");
    } else if (!strncasecmp(addr, "file://", 7)) {
        u->scheme = 'f';
        snprintf(u->path, sizeof u->path, "%s", addr + 7);
        return u->path[0] ? 0 : -1;
    } else {
        return -1;
    }
    size_t alen = strcspn(p, "/?#");
    char auth[300];
    if (alen == 0 || alen >= sizeof auth) return -1;
    memcpy(auth, p, alen);
    auth[alen] = 0;
    snprintf(u->path, sizeof u->path, "%s%s", p[alen] == '/' ? "" : "/", p + alen);
    char *hash = strchr(u->path, '#');
    if (hash) *hash = 0;
    char *port = NULL;
    if (*auth == '[') {
        char *end = strchr(auth, ']');
        if (!end) return -1;
        *end = 0;
        snprintf(u->host, sizeof u->host, "%s", auth + 1);
        if (end[1] == ':') port = end + 2;
    } else {
        port = strchr(auth, ':');
        if (port) *port++ = 0;
        snprintf(u->host, sizeof u->host, "%s", auth);
    }
    if (!u->host[0]) return -1;
    if (port && *port) snprintf(u->port, sizeof u->port, "%s", port);
    return 0;
}

static int is_default_port(const http_url *u)
{
    return (u->scheme == 'h' && !strcmp(u->port, "80")) ||
           (u->scheme == 's' && !strcmp(u->port, "443"));
}


/* ---------- the connection ---------- */

static void conn_close(conn *c)
{
    if (!c) return;
    if (c->fd >= 0) {
        if (c->tls) t48_tls_close(c->fd);
        else close(c->fd);
    }
    c->fd = -1;
    c->tls = 0;
}

static void conn_free(conn *c)
{
    if (!c) return;
    conn_close(c);
    free(c->body);
    free(c);
}

static int conn_open(conn *c, const http_url *u, char *err, size_t errn)
{
    struct addrinfo hints = {0}, *res = NULL, *ai;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(u->host, u->port, &hints, &res) != 0 || !res) {
        snprintf(err, errn, "Unknown host");
        return -1;
    }
    int fd = -1, last = ETIMEDOUT;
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
        return -1;
    }
    if (u->scheme == 's') {
        /* the firmware's TLS helper takes the connection over, against the phone's CA list */
        t48_tls_opts o = {0};
        o.timeout_s = TLS_MS / 1000;
        int t = t48_tls_wrap(fd, u->host, &o, NULL, err, errn);
        if (t < 0) { close(fd); return -1; }
        fd = t;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        c->tls = 1;
    }
    c->fd = fd;
    return 0;
}

static int conn_write(conn *c, const char *b, size_t n)
{
    long long deadline = now_ms() + IO_MS;
    while (n) {
        ssize_t r = send(c->fd, b, n, MSG_NOSIGNAL);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            if (wait_fd(c->fd, POLLOUT, deadline) < 0) return -1;
            continue;
        }
        if (r <= 0) return -1;
        b += r;
        n -= (size_t)r;
    }
    return 0;
}

/* 1 with bytes, 0 at the end, -1 on a timeout or a broken connection. */
static int conn_fill(conn *c)
{
    long long deadline = now_ms() + IO_MS;
    c->in_pos = 0;
    for (;;) {
        if (wait_fd(c->fd, POLLIN, deadline) < 0) return -1;
        ssize_t r = recv(c->fd, c->in, sizeof c->in, 0);
        if (r > 0) {
            c->in_have = (size_t)r;
            return 1;
        }
        if (r == 0) return 0;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
        return -1;
    }
}

/* one line without its CR LF: its length, or -1 */
static int read_line(conn *c, char *line, size_t max)
{
    size_t n = 0;
    for (;;) {
        if (c->in_pos == c->in_have && conn_fill(c) <= 0) return -1;
        char ch = (char)c->in[c->in_pos++];
        if (ch == '\n') break;
        if (n + 1 < max) line[n++] = ch;
    }
    if (n && line[n - 1] == '\r') n--;
    line[n] = 0;
    return (int)n;
}

static int grow(conn *c, size_t need)
{
    if (need > BODY_MAX) return -1;
    if (need + 1 <= c->cap) return 0;
    size_t cap = c->cap ? c->cap : 65536;
    while (cap < need + 1) cap *= 2;
    unsigned char *b = realloc(c->body, cap);
    if (!b) return -1;
    c->body = b;
    c->cap = cap;
    return 0;
}

/* n bytes onto the body at *len; 0, or -1 (closed, failed or too big) */
static int read_n(conn *c, size_t *len, size_t n)
{
    if (grow(c, *len + n) < 0) return -1;
    while (n) {
        if (c->in_pos == c->in_have && conn_fill(c) <= 0) return -1;
        size_t k = c->in_have - c->in_pos;
        if (k > n) k = n;
        memcpy(c->body + *len, c->in + c->in_pos, k);
        c->in_pos += k;
        *len += k;
        n -= k;
    }
    return 0;
}

/* ---------- a file, for the tests ---------- */

static int get_file(const http_url *u, char **body, size_t *len, char *err, size_t errn)
{
    FILE *fp = fopen(u->path, "rb");
    if (!fp) {
        snprintf(err, errn, "No such file");
        return -1;
    }
    conn *c = calloc(1, sizeof *c);
    if (!c) {
        fclose(fp);
        snprintf(err, errn, "Out of memory");
        return -1;
    }
    c->fd = -1;
    *len = 0;
    for (;;) {
        if (grow(c, *len + 65536) < 0) {
            fclose(fp);
            free(c->body);
            free(c);
            snprintf(err, errn, "File too big");
            return -1;
        }
        size_t r = fread(c->body + *len, 1, 65536, fp);
        *len += r;
        if (r < 65536) break;
    }
    fclose(fp);
    c->body[*len] = 0;
    *body = (char *)c->body;
    free(c);
    return 0;
}

/* ---------- a request ---------- */

static int read_answer(conn *c, int *status, char **body, size_t *len, char *err, size_t errn)
{
    char line[2048];
    if (read_line(c, line, sizeof line) < 0) {
        snprintf(err, errn, "No answer");
        return -1;
    }
    if (strncmp(line, "HTTP/1.", 7) || strlen(line) < 12) {
        snprintf(err, errn, "Not HTTP");
        return -1;
    }
    *status = atoi(line + 9);
    long long clen = -1;
    int chunked = 0;
    for (int i = 0; i < 200; i++) {
        int n = read_line(c, line, sizeof line);
        if (n < 0) {
            snprintf(err, errn, "Cut off");
            return -1;
        }
        if (n == 0) break;
        char *v = strchr(line, ':');
        if (!v) continue;
        *v++ = 0;
        while (*v == ' ' || *v == '\t') v++;
        if (!strcasecmp(line, "Content-Length")) clen = atoll(v);
        else if (!strcasecmp(line, "Transfer-Encoding") && strcasestr(v, "chunked")) chunked = 1;
    }
    *len = 0;
    int bad = 0;
    if (chunked) {
        for (;;) {
            if (read_line(c, line, sizeof line) < 0) { bad = 1; break; }
            char *end = NULL;
            unsigned long n = strtoul(line, &end, 16);
            if (end == line) { bad = 1; break; }
            if (!n) {
                while (read_line(c, line, sizeof line) > 0) {}
                break;
            }
            if (read_n(c, len, n) < 0 || read_line(c, line, sizeof line) < 0) { bad = 1; break; }
        }
    } else if (clen >= 0) {
        if (clen > BODY_MAX || read_n(c, len, (size_t)clen) < 0) bad = 1;
    } else if (*status != 204 && *status != 304) {
        for (;;) {
            if (c->in_pos == c->in_have && conn_fill(c) <= 0) break;
            size_t k = c->in_have - c->in_pos;
            if (grow(c, *len + k) < 0) { bad = 1; break; }
            memcpy(c->body + *len, c->in + c->in_pos, k);
            *len += k;
            c->in_pos = c->in_have;
        }
    }
    if (bad) {
        snprintf(err, errn, *len >= BODY_MAX ? "Answer too big" : "Cut off");
        return -1;
    }
    if (grow(c, *len) < 0) {
        snprintf(err, errn, "Out of memory");
        return -1;
    }
    c->body[*len] = 0;
    *body = (char *)c->body;
    c->body = NULL;
    return 0;
}

/* The whole exchange. 0 with *status and a body for any HTTP answer; -1 when
 * the request never got one. net.c needs a 403's words, so it takes the
 * status too. */
int http_post_json_status(const char *url, const char *json, int *status,
                          char **body, size_t *len, char *err, size_t errn);

int http_post_json_status(const char *url, const char *json, int *status,
                          char **body, size_t *len, char *err, size_t errn)
{
    http_url u;
    *body = NULL;
    *len = 0;
    *status = 0;
    if (parse_url(url, &u) < 0 || u.scheme == 'f') {
        snprintf(err, errn, "Not an address");
        return -1;
    }
    conn *c = calloc(1, sizeof *c);
    if (!c) {
        snprintf(err, errn, "Out of memory");
        return -1;
    }
    c->fd = -1;
    if (conn_open(c, &u, err, errn) < 0) {
        conn_free(c);
        return -1;
    }
    char hostlit[160];
    snprintf(hostlit, sizeof hostlit, "%s%s%s%s%s",
             strchr(u.host, ':') ? "[" : "", u.host, strchr(u.host, ':') ? "]" : "",
             is_default_port(&u) ? "" : ":", is_default_port(&u) ? "" : u.port);
    size_t jl = strlen(json);
    size_t need = strlen(u.path) + strlen(hostlit) + jl + 512;
    char *req = malloc(need);
    if (!req) {
        conn_free(c);
        snprintf(err, errn, "Out of memory");
        return -1;
    }
    snprintf(req, need,
             "POST %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nAccept: */*\r\n"
             "Content-Type: application/json\r\nContent-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             u.path, hostlit, agent, jl, json);
    int r = conn_write(c, req, strlen(req));
    free(req);
    if (r == 0) r = read_answer(c, status, body, len, err, errn);
    conn_free(c);
    return r;
}

static int request_get(const char *url, int *status, char **body, size_t *len,
                       char *err, size_t errn)
{
    http_url u;
    *body = NULL;
    *len = 0;
    *status = 0;
    if (parse_url(url, &u) < 0) {
        snprintf(err, errn, "Not an address");
        return -1;
    }
    if (u.scheme == 'f') {
        int r = get_file(&u, body, len, err, errn);
        if (r == 0) *status = 200;
        return r;
    }
    conn *c = calloc(1, sizeof *c);
    if (!c) {
        snprintf(err, errn, "Out of memory");
        return -1;
    }
    c->fd = -1;
    if (conn_open(c, &u, err, errn) < 0) {
        conn_free(c);
        return -1;
    }
    char hostlit[160];
    snprintf(hostlit, sizeof hostlit, "%s%s%s%s%s",
             strchr(u.host, ':') ? "[" : "", u.host, strchr(u.host, ':') ? "]" : "",
             is_default_port(&u) ? "" : ":", is_default_port(&u) ? "" : u.port);
    size_t need = strlen(u.path) + strlen(hostlit) + strlen(agent) + 256;
    char *req = malloc(need);
    if (!req) {
        conn_free(c);
        snprintf(err, errn, "Out of memory");
        return -1;
    }
    snprintf(req, need,
             "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nAccept: */*\r\n"
             "Connection: close\r\n\r\n",
             u.path, hostlit, agent);
    int r = conn_write(c, req, strlen(req));
    free(req);
    if (r == 0) r = read_answer(c, status, body, len, err, errn);
    conn_free(c);
    return r;
}

/* ---------- what the rest of the app calls ---------- */

int http_get(const char *url, char **body, size_t *len, char *err, size_t errn)
{
    int status = 0;
    if (request_get(url, &status, body, len, err, errn) < 0) return -1;
    if (status < 200 || status > 299) {
        http_free(*body);
        *body = NULL;
        *len = 0;
        if (status == 404) snprintf(err, errn, "Not found (HTTP 404)");
        else if (status == 401 || status == 403) snprintf(err, errn, "Login refused");
        else snprintf(err, errn, "HTTP %d", status);
        return -1;
    }
    return 0;
}

int http_post_json(const char *url, const char *json, char **body, size_t *len,
                   char *err, size_t errn)
{
    int status = 0;
    return http_post_json_status(url, json, &status, body, len, err, errn);
}

void http_free(void *body)
{
    free(body);
}
