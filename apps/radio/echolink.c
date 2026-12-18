// SPDX-License-Identifier: AGPL-3.0-or-later
/* echolink: EchoLink's packets and the client device. See echolink.h. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "echolink.h"

#define VERSION "T48 Radio"
#define TCP_MS 10000              /* an addressing server request, connect to close */
#define HELLO_MS 5000             /* asking a node for a QSO: again after this */
#define HELLO_TRIES 3
#define KEEP_MS 10000             /* SDES and station information to the node */
#define LOST_MS 60000             /* nothing from the node for this long: the QSO is lost */
#define LOGIN_MS (5 * 60000)      /* logged in again while in a QSO: a login lasts about 7 minutes */
#define RETRY_FIRST_MS 5000
#define RETRY_MAX_MS 120000
#define OFFLINE_MS 60000          /* a node not logged in is looked up again no sooner */

enum { S_IDLE, S_LOGIN, S_LOOKUP, S_CALL, S_UP, S_WAIT, S_REFUSED };
enum { R_NONE, R_LOGIN, R_LOOKUP, R_OFF };

int el_callsign_ok(const char *c)
{
    int n = 0;
    for (; c[n]; n++)
        if (!((c[n] >= 'A' && c[n] <= 'Z') || (c[n] >= 'a' && c[n] <= 'z') || (c[n] >= '0' && c[n] <= '9') || strchr("*-/.", c[n])))
            return 0;
    return n >= 1 && n <= EL_CALL_MAX;
}

/* ---------- packets ---------- */

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

int el_audio_pack(uint8_t *out, uint16_t seq, uint32_t ssrc, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES])
{
    out[0] = 0xC0;   /* EchoLink's version 3, no padding, extension or CSRCs */
    out[1] = 0x03;   /* payload type 3, GSM */
    put16(out + 2, seq);
    put32(out + 4, 0);   /* the timestamp, always 0 */
    put32(out + 8, ssrc);
    for (int i = 0; i < EL_FRAMES; i++) memcpy(out + 12 + i * EL_GSM_BYTES, gsm[i], EL_GSM_BYTES);
    return EL_AUDIO_LEN;
}

int el_audio_unpack(const uint8_t *p, int len, uint16_t *seq, uint32_t *ssrc, uint8_t gsm[EL_FRAMES][EL_GSM_BYTES])
{
    if (len != EL_AUDIO_LEN || p[0] != 0xC0 || (p[1] & 0x7F) != 3) return -1;
    *seq = get16(p + 2);
    *ssrc = get32(p + 8);
    for (int i = 0; i < EL_FRAMES; i++) memcpy(gsm[i], p + 12 + i * EL_GSM_BYTES, EL_GSM_BYTES);
    return 0;
}

/* an SDES item; 0, or -1 if it does not fit (keeping room for the padding) */
static int item(uint8_t *out, int *n, int cap, int type, const void *v, int len)
{
    if (len > 255 || *n + 2 + len + 8 > cap) return -1;
    out[(*n)++] = (uint8_t)type;
    out[(*n)++] = (uint8_t)len;
    memcpy(out + *n, v, (size_t)len);
    *n += len;
    return 0;
}

/* the RTCP header and SDES header before the items, and the two paddings after:
 * zeros to end the items at a 4-byte boundary (always at least one), then the RTCP
 * padding, its count in its last byte (always 4 here, the length being whole). */
static int sdes_finish(uint8_t *out, int n, uint32_t ssrc)
{
    int z = 4 - n % 4;
    memset(out + n, 0, (size_t)z);
    n += z;
    memset(out + n, 0, 3);
    out[n + 3] = 4;
    n += 4;
    out[0] = 0xC0; out[1] = 0xC9;   /* EchoLink's RTCP: always "receiver report" */
    put16(out + 2, 1);
    put32(out + 4, ssrc);
    out[8] = 0xE1; out[9] = 0xCA;   /* SDES */
    put16(out + 10, (uint16_t)((n - 12) / 4));
    put32(out + 12, ssrc);
    return n;
}

static int port_items(uint8_t *out, int *n, int cap)
{
    if (item(out, n, cap, 8, "\x01P5198", 6) < 0) return -1;   /* as every client sends */
    return item(out, n, cap, 8, "\x01" "D0", 3);                /* no DTMF keypad */
}

int el_sdes_pack(uint8_t *out, int cap, const char *callsign, const char *name, uint32_t ssrc, const char *version)
{
    char who[128], id[9];
    int n = 16, cl = (int)strlen(callsign);
    /* the callsign, spaced out to 15 columns, then the name, as the EchoLink client sends */
    snprintf(who, sizeof who, "%-*s%s", cl < 15 ? 15 : cl + 1, callsign, name);
    snprintf(id, sizeof id, "%08X", (unsigned)ssrc);
    if (item(out, &n, cap, 1, "CALLSIGN", 8) < 0 || item(out, &n, cap, 2, who, (int)strlen(who)) < 0 ||
        item(out, &n, cap, 3, "CALLSIGN", 8) < 0 || item(out, &n, cap, 4, id, 8) < 0 ||
        item(out, &n, cap, 6, version, (int)strlen(version)) < 0 || port_items(out, &n, cap) < 0)
        return -1;
    return sdes_finish(out, n, ssrc);
}

int el_open_pack(uint8_t *out, int cap, const char *callsign, const char *node_ip)
{
    int n = 16;
    if (item(out, &n, cap, 1, callsign, (int)strlen(callsign)) < 0 || item(out, &n, cap, 2, "", 0) < 0 ||
        item(out, &n, cap, 3, node_ip, (int)strlen(node_ip)) < 0 || item(out, &n, cap, 4, "", 0) < 0 ||
        item(out, &n, cap, 5, "OPEN", 4) < 0 || item(out, &n, cap, 6, "", 0) < 0 || port_items(out, &n, cap) < 0)
        return -1;
    return sdes_finish(out, n, 0);
}

int el_bye_pack(uint8_t *out, uint32_t ssrc)
{
    out[0] = 0xC0; out[1] = 0xC9;
    put16(out + 2, 1);
    put32(out + 4, ssrc);
    out[8] = 0xE1; out[9] = 0xCB;   /* BYE */
    put16(out + 10, 4);
    put32(out + 12, ssrc);
    out[16] = 7;                     /* the reason, which every client gives */
    memcpy(out + 17, "jan2002", 7);
    memset(out + 24, 0, 3);
    out[27] = 4;
    return 28;
}

static void text_copy(char *out, int n, const uint8_t *p, int len)
{
    int k = 0;
    for (int i = 0; i < len && k + 1 < n; i++)
        out[k++] = p[i] >= 32 && p[i] < 127 ? (char)p[i] : '?';
    out[k] = 0;
}

enum el_rtcp el_rtcp_parse(const uint8_t *p, int len, struct el_peer *who)
{
    memset(who, 0, sizeof *who);
    if (len < 12 || p[0] != 0xC0 || p[1] != 0xC9) return EL_RTCP_BAD;
    int pad = p[len - 1];
    if (pad > len - 12) return EL_RTCP_BAD;
    int end = len - pad;
    if (p[8] != 0xE1) return EL_RTCP_OTHER;
    if (p[9] == 0xCB) return EL_RTCP_BYE;
    if (p[9] != 0xCA || end < 16) return EL_RTCP_OTHER;
    char first[EL_CALL_MAX + 1] = "";
    for (int i = 16; i + 2 <= end;) {
        int type = p[i], n = p[i + 1];
        if (type == 0) break;   /* the end of the items */
        if (i + 2 + n > end) return EL_RTCP_BAD;
        const uint8_t *v = p + i + 2;
        if (type == 1) {
            text_copy(first, sizeof first, v, n);
        } else if (type == 2) {
            /* "CALLSIGN       Name" */
            int c = 0;
            while (c < n && v[c] != ' ') c++;
            text_copy(who->callsign, sizeof who->callsign, v, c);
            while (c < n && v[c] == ' ') c++;
            text_copy(who->name, sizeof who->name, v + c, n - c);
        } else if (type == 5) {
            text_copy(who->note, sizeof who->note, v, n);
        }
        i += 2 + n;
    }
    /* PING and OPEN put the callsign in the first item */
    if (!who->callsign[0] && strcmp(first, "CALLSIGN")) snprintf(who->callsign, sizeof who->callsign, "%s", first);
    return EL_RTCP_SDES;
}

int el_info_pack(uint8_t *out, int cap, const char *text, uint32_t ssrc)
{
    int n = (int)strlen(text);
    if (6 + n + 1 + 4 > cap) return -1;
    memcpy(out, "oNDATA", 6);
    memcpy(out + 6, text, (size_t)n);
    out[6 + n] = 0;
    put32(out + 6 + n + 1, ssrc);   /* the client's SSRC after the text */
    return 6 + n + 1 + 4;
}

enum el_text el_text_parse(const uint8_t *p, int len, char *out, int n)
{
    if (len < 6 || memcmp(p, "oNDATA", 6)) return EL_TEXT_NONE;
    const uint8_t *t = p + 6;
    int tl = 0;
    while (6 + tl < len && t[tl]) tl++;
    /* a \r first, or CONF, is station information; anything else is chat */
    enum el_text kind = (tl > 0 && t[0] == '\r') || (tl >= 4 && !memcmp(t, "CONF", 4)) ? EL_TEXT_INFO : EL_TEXT_CHAT;
    int k = 0, i = kind == EL_TEXT_INFO && t[0] == '\r' ? 1 : 0;
    for (; i < tl && k + 1 < n; i++) {
        uint8_t c = t[i];
        if (c == '\r' || c == '\n') out[k++] = '\n';
        else out[k++] = c >= 32 && c < 127 ? (char)c : '?';
    }
    while (k && out[k - 1] == '\n') k--;
    out[k] = 0;
    return kind;
}

int el_login_pack(char *out, int cap, const char *callsign, const char *password, const char *status,
                  const char *hhmm, const char *location)
{
    char st[32], call[32];
    int k = 0;
    for (; callsign[k] && k < (int)sizeof call - 1; k++) call[k] = callsign[k] >= 'a' && callsign[k] <= 'z' ? (char)(callsign[k] - 32) : callsign[k];
    call[k] = 0;
    /* as svxlink's echolib sends: the status with the protocol's version, and the time but for OFF */
    if (!strcmp(status, "OFF")) snprintf(st, sizeof st, "OFF-V3.40");
    else snprintf(st, sizeof st, "%s%s(%.5s)", status, !strcmp(status, "ONLINE") ? "3.38" : "3.40", hhmm);
    int n = snprintf(out, (size_t)cap, "l%s\xac\xac%s\r%s\r%.30s\r", call, password, st, location);
    return n < 0 || n >= cap ? -1 : n;
}

int el_lookup_parse(const char *p, int len, char *ip, int ipn, int *node)
{
    char tok[4][64];
    int nt = 0, k = 0;
    while (len > 0 && (p[len - 1] == ' ')) len--;
    if (len >= 1 && p[0] == '0' && (len == 1 || p[1] == '\r' || p[1] == '\n')) return 0;
    /* callsign, location [status], node number, address: each ended by \n (or \r) */
    for (int i = 0; i < len && nt < 4; i++) {
        if (p[i] == '\n' || p[i] == '\r') {
            if (i > 0 && p[i] == '\n' && p[i - 1] == '\r') continue;
            tok[nt][k] = 0;
            nt++;
            k = 0;
            continue;
        }
        if (k < 63) tok[nt][k++] = p[i];
    }
    if (nt < 4) return -1;
    struct in_addr a;
    if (inet_pton(AF_INET, tok[3], &a) != 1) return -1;
    snprintf(ip, (size_t)ipn, "%s", tok[3]);
    *node = atoi(tok[2]);
    return 1;
}

/* ---------- the client ---------- */

static void tell(struct elnet *n, enum net_link link, const char *code, const char *text)
{
    n->link = link;
    if (n->on_link) n->on_link(n->ctx, link, code, text);
}

static void close_fd(int *fd)
{
    if (*fd >= 0) close(*fd);
    *fd = -1;
}

static void tcp_close(struct elnet *n)
{
    close_fd(&n->tcp);
    n->req = R_NONE;
}

static void udp_close(struct elnet *n)
{
    close_fd(&n->rtp);
    close_fd(&n->rtcp);
}

void elnet_init(struct elnet *n)
{
    memset(n, 0, sizeof *n);
    n->rtp = n->rtcp = n->tcp = -1;
}

static void retry(struct elnet *n, long long now, int at_least_ms, const char *code, const char *text)
{
    tcp_close(n);
    n->step = S_WAIT;
    int ms = n->retry_ms > at_least_ms ? n->retry_ms : at_least_ms;
    n->retry_at = now + ms * 1000LL;
    n->retry_ms = n->retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : n->retry_ms * 2;
    tell(n, NET_CONNECTING, code, text);
}

static void refuse(struct elnet *n, const char *code, const char *text)
{
    tcp_close(n);
    n->step = S_REFUSED;
    tell(n, NET_DOWN, code, text);
}

/* a request to the addressing server: connect, send, read until it closes */
static int tcp_request(struct elnet *n, int req, const char *text, int len, long long now)
{
    tcp_close(n);
    n->tcp = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (n->tcp < 0) return -1;
    if (connect(n->tcp, (struct sockaddr *)&n->dir, sizeof n->dir) < 0 && errno != EINPROGRESS) { tcp_close(n); return -1; }
    memcpy(n->tx, text, (size_t)len);
    n->txn = len;
    n->txoff = 0;
    n->rxn = 0;
    n->req = req;
    n->deadline = now + TCP_MS * 1000LL;
    return 0;
}

static long long mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

static void hhmm(char out[6])
{
    time_t t = time(NULL);
    struct tm tm;
    strftime(out, 6, "%H:%M", localtime_r(&t, &tm));
}

static int login(struct elnet *n, const char *status, long long now)
{
    char b[256], hm[6];
    hhmm(hm);
    int len = el_login_pack(b, sizeof b, n->cfg.callsign, n->cfg.password, status, hm, n->cfg.location);
    return len < 0 ? -1 : tcp_request(n, !strcmp(status, "OFF") ? R_OFF : R_LOGIN, b, len, now);
}

static int udp_bind(int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (fd >= 0 && bind(fd, (struct sockaddr *)&a, sizeof a) < 0) close_fd(&fd);
    return fd;
}

static void begin(struct elnet *n, long long now)
{
    struct addrinfo hints, *res = NULL;
    char port[8];
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port, sizeof port, "%d", n->cfg.port);
    if (getaddrinfo(n->cfg.host, port, &hints, &res) != 0 || !res) { retry(n, now, 0, "unreachable", "Server not found"); return; }
    memcpy(&n->dir, res->ai_addr, sizeof n->dir);
    freeaddrinfo(res);
    if (n->rtp < 0) n->rtp = udp_bind(n->cfg.rtp_port);
    if (n->rtcp < 0) n->rtcp = udp_bind(n->cfg.rtp_port + 1);
    if (n->rtp < 0 || n->rtcp < 0) {
        char t[48];
        udp_close(n);
        snprintf(t, sizeof t, "Port %d or %d in use", n->cfg.rtp_port, n->cfg.rtp_port + 1);
        refuse(n, "echolink.port_in_use", t);
        return;
    }
    if (login(n, "BUSY", now) < 0) { retry(n, now, 0, "unreachable", "No route to server"); return; }
    n->step = S_LOGIN;
    tell(n, NET_CONNECTING, NULL, NULL);
}

void elnet_start(struct elnet *n, const struct elnet_cfg *cfg, long long now)
{
    elnet_stop(n);
    n->cfg = *cfg;
    if (!n->cfg.port) n->cfg.port = EL_DIR_PORT;
    if (!n->cfg.rtp_port) n->cfg.rtp_port = EL_PORT;
    if (!n->cfg.peer_port) n->cfg.peer_port = EL_PORT;
    n->retry_ms = RETRY_FIRST_MS;
    if (!cfg->callsign[0] || !cfg->password[0]) { refuse(n, "login_refused", "No EchoLink callsign or password"); return; }
    if (!cfg->node[0]) { refuse(n, "echolink.no_node", "No node to connect to"); return; }
    begin(n, now);
}

static void send_to(int fd, const struct sockaddr_in *to, const void *p, int len, unsigned long *count)
{
    if (fd >= 0 && sendto(fd, p, (size_t)len, 0, (const struct sockaddr *)to, sizeof *to) > 0 && count) (*count)++;
}

static struct sockaddr_in peer_rtcp(const struct elnet *n)
{
    struct sockaddr_in a = n->peer;
    a.sin_port = htons((uint16_t)(ntohs(n->peer.sin_port) + 1));
    return a;
}

/* who we are, to the node: SDES on its RTCP port, and our station information on its RTP port */
static void keep(struct elnet *n, int both)
{
    uint8_t b[600];
    char info[256];
    struct sockaddr_in rc = peer_rtcp(n);
    int len = el_sdes_pack(b, sizeof b, n->cfg.callsign, n->cfg.name, n->ssrc, VERSION);
    if (len > 0) {
        /* the first time from both our ports, so a router lets the answers in on each */
        if (both) send_to(n->rtp, &rc, b, len, &n->tx_packets);
        send_to(n->rtcp, &rc, b, len, &n->tx_packets);
    }
    snprintf(info, sizeof info, "\r%s\r%s\r%s\r%s\r", n->cfg.callsign, n->cfg.name, n->cfg.location, VERSION);
    len = el_info_pack(b, sizeof b, info, n->ssrc);
    if (len > 0) send_to(n->rtp, &n->peer, b, len, &n->tx_packets);
}

void elnet_stop(struct elnet *n)
{
    if (n->step == S_UP || n->step == S_CALL) {
        uint8_t b[28];
        struct sockaddr_in rc = peer_rtcp(n);
        el_bye_pack(b, n->ssrc);
        send_to(n->rtcp, &rc, b, 28, &n->tx_packets);
    }
    udp_close(n);
    int was = n->step;
    tcp_close(n);
    n->step = S_IDLE;
    /* logged in: say OFF, finished by elnet_events() if the app keeps going */
    if (was != S_IDLE && was != S_REFUSED && n->dir.sin_family) login(n, "OFF", mono_us());
    if (n->link != NET_DOWN) tell(n, NET_DOWN, NULL, NULL);
}

int elnet_poll(const struct elnet *n, struct pollfd *p)
{
    int k = 0;
    if (n->rtp >= 0) p[k++] = (struct pollfd){n->rtp, POLLIN, 0};
    if (n->rtcp >= 0) p[k++] = (struct pollfd){n->rtcp, POLLIN, 0};
    if (n->tcp >= 0) p[k++] = (struct pollfd){n->tcp, (short)(n->txoff < n->txn ? POLLOUT : POLLIN), 0};
    return k;
}

static void up(struct elnet *n, long long now)
{
    n->step = S_UP;
    n->retry_ms = RETRY_FIRST_MS;
    n->next_keep = now + KEEP_MS * 1000LL;
    tell(n, NET_UP, NULL, NULL);
}

/* the node is at ip: ask the addressing server to tell it (for one behind a
 * router), then say hello from both our ports */
static void call_node(struct elnet *n, const char *ip, long long now)
{
    uint8_t b[256];
    memset(&n->peer, 0, sizeof n->peer);
    n->peer.sin_family = AF_INET;
    n->peer.sin_port = htons((uint16_t)n->cfg.peer_port);
    inet_pton(AF_INET, ip, &n->peer.sin_addr);
    struct sockaddr_in d = n->dir;
    d.sin_port = htons(EL_PORT + 1);
    int len = el_open_pack(b, sizeof b, n->cfg.callsign, ip);
    if (len > 0) send_to(n->rtcp, &d, b, len, NULL);
    n->ssrc = (uint32_t)rand() ^ (uint32_t)now;
    n->seq = 0;
    n->tries = 1;
    n->step = S_CALL;
    n->deadline = now + HELLO_MS * 1000LL;
    n->last_rx = now;
    keep(n, 1);
}

static void tcp_done(struct elnet *n, long long now)
{
    int req = n->req;
    char ip[32];
    int node, r;
    n->rx[n->rxn] = 0;
    tcp_close(n);
    switch (req) {
    case R_LOGIN:
        if (strncmp(n->rx, "OK", 2)) {
            if (n->step == S_LOGIN) refuse(n, "login_refused", "EchoLink login refused");
            break;
        }
        n->next_login = now + LOGIN_MS * 1000LL;
        if (n->step == S_LOGIN) {
            char b[64];
            int len = snprintf(b, sizeof b, "V%s\n", n->cfg.node);
            if (tcp_request(n, R_LOOKUP, b, len, now) < 0) { retry(n, now, 0, "unreachable", "No route to server"); break; }
            n->step = S_LOOKUP;
        }
        break;
    case R_LOOKUP:
        r = el_lookup_parse(n->rx, n->rxn, ip, sizeof ip, &node);
        if (r == 1) call_node(n, ip, now);
        else if (r == 0) retry(n, now, OFFLINE_MS, "echolink.node_offline", "Node not online");
        else retry(n, now, 0, "unreachable", "Bad answer from server");
        break;
    }
}

static void tcp_fail(struct elnet *n, long long now)
{
    int req = n->req;
    tcp_close(n);
    if (req == R_LOGIN && n->step == S_LOGIN) retry(n, now, 0, "unreachable", "No answer from server");
    else if (req == R_LOOKUP && n->step == S_LOOKUP) retry(n, now, 0, "unreachable", "No answer from server");
}

static void tcp_event(struct elnet *n, short ev, long long now)
{
    if (n->txoff < n->txn) {
        if (!(ev & (POLLOUT | POLLERR | POLLHUP))) return;
        ssize_t w = send(n->tcp, n->tx + n->txoff, (size_t)(n->txn - n->txoff), MSG_NOSIGNAL);
        if (w < 0) { if (errno != EAGAIN && errno != EINTR) tcp_fail(n, now); return; }
        n->txoff += (int)w;
        return;
    }
    for (;;) {
        ssize_t r = recv(n->tcp, n->rx + n->rxn, sizeof n->rx - 1 - (size_t)n->rxn, 0);
        if (r > 0) {
            n->rxn += (int)r;
            if (n->rxn >= (int)sizeof n->rx - 1) { tcp_done(n, now); return; }   /* more than any answer we ask for */
            continue;
        }
        if (r == 0) { tcp_done(n, now); return; }
        if (errno != EAGAIN && errno != EINTR) tcp_fail(n, now);
        return;
    }
}

static void udp_event(struct elnet *n, int fd, long long now)
{
    uint8_t p[1500];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t r = recvfrom(fd, p, sizeof p, 0, (struct sockaddr *)&from, &fl);
        if (r < 0) return;
        int len = (int)r;
        /* only the node we called; another station calling us is not answered yet */
        if ((n->step != S_CALL && n->step != S_UP) || from.sin_addr.s_addr != n->peer.sin_addr.s_addr) continue;
        n->rx_packets++;
        n->last_rx = now;
        if (fd == n->rtcp) {
            struct el_peer who;
            enum el_rtcp t = el_rtcp_parse(p, len, &who);
            if (t == EL_RTCP_SDES) {   /* a link or repeater says PING in its own: still its answer */
                n->who = who;
                if (n->step == S_CALL) up(n, now);
            } else if (t == EL_RTCP_BYE) {
                n->step = S_IDLE;   /* no BYE back */
                refuse(n, "echolink.bye", "The node ended the QSO");
                return;
            }
            continue;
        }
        uint8_t gsm[EL_FRAMES][EL_GSM_BYTES];
        uint16_t seq;
        uint32_t ssrc;
        char text[EL_TEXT_MAX];
        if (n->step != S_UP) continue;
        if (el_audio_unpack(p, len, &seq, &ssrc, gsm) == 0) {
            if (ssrc != n->ssrc && n->on_audio) n->on_audio(n->ctx, gsm);   /* our own, come back round a loop: not played */
        } else {
            enum el_text k = el_text_parse(p, len, text, sizeof text);
            if (k != EL_TEXT_NONE && n->on_text) n->on_text(n->ctx, k, text);
        }
    }
}

void elnet_events(struct elnet *n, const struct pollfd *p, int count, long long now)
{
    for (int i = 0; i < count; i++) {
        if (!p[i].revents) continue;
        if (p[i].fd == n->tcp && n->tcp >= 0) tcp_event(n, p[i].revents, now);
        else if ((p[i].fd == n->rtp || p[i].fd == n->rtcp) && p[i].fd >= 0) udp_event(n, p[i].fd, now);
    }
}

void elnet_tick(struct elnet *n, long long now)
{
    /* the addressing server's time is up (no request is open while a node is asked, whose
     * wait uses the same deadline) */
    if (n->tcp >= 0 && now >= n->deadline) tcp_fail(n, now);
    switch (n->step) {
    case S_CALL:
        if (now < n->deadline) break;
        if (n->tries >= HELLO_TRIES) { retry(n, now, 0, "unreachable", "No answer from node"); break; }
        n->tries++;
        n->deadline = now + HELLO_MS * 1000LL;
        keep(n, 1);
        break;
    case S_UP:
        if (now - n->last_rx > LOST_MS * 1000LL) { retry(n, now, 0, "link_lost", "Link lost"); break; }
        if (now >= n->next_keep) {
            keep(n, 0);
            n->next_keep = now + KEEP_MS * 1000LL;
        }
        if (now >= n->next_login && n->tcp < 0) {
            n->next_login = now + LOGIN_MS * 1000LL;
            login(n, "BUSY", now);
        }
        break;
    case S_WAIT:
        if (now >= n->retry_at) begin(n, now);
        break;
    }
}

int elnet_busy(const struct elnet *n) { return n->tcp >= 0; }

int elnet_send_audio(struct elnet *n, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES])
{
    uint8_t p[EL_AUDIO_LEN];
    if (n->step != S_UP) return -1;
    el_audio_pack(p, n->seq++, n->ssrc, gsm);
    send_to(n->rtp, &n->peer, p, EL_AUDIO_LEN, &n->tx_packets);
    return 0;
}
