// SPDX-License-Identifier: AGPL-3.0-or-later
/* net: the homebrew network client. See net.h and homebrew.h.
 *
 * Link reasons (RADIO-DESIGN.md, Connection): unreachable, login_refused,
 * link_lost. A refused login is not tried again by itself. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "net.h"
#include "sha256.h"

#define STEP_MS 5000             /* an answer to each step of the login */
#define PING_MS 5000
#define LOST_MS 20000            /* no pong for this long: the link is lost */
#define RETRY_FIRST_MS 2000
#define RETRY_MAX_MS 60000

enum { S_IDLE, S_SALT, S_AUTH, S_CONFIG, S_OPTIONS, S_UP, S_WAIT, S_REFUSED };

void net_init(struct net *n)
{
    memset(n, 0, sizeof *n);
    n->fd = -1;
}

static void tell(struct net *n, enum net_link link, const char *code, const char *text)
{
    n->link = link;
    if (n->on_link) n->on_link(n->ctx, link, code, text);
}

static void send_raw(struct net *n, const void *p, size_t len)
{
    if (n->fd >= 0) send(n->fd, p, len, 0);
}

static void send_id(struct net *n, const char *tag)
{
    uint8_t p[16];
    size_t l = strlen(tag);
    memcpy(p, tag, l);
    hb_put32(p + l, n->cfg.id);
    send_raw(n, p, l + 4);
}

static void close_sock(struct net *n)
{
    if (n->fd >= 0) close(n->fd);
    n->fd = -1;
}

/* try again later, after a growing wait */
static void retry(struct net *n, long long now, const char *code, const char *text)
{
    close_sock(n);
    n->step = S_WAIT;
    n->retry_at = now + n->retry_ms * 1000LL;
    n->retry_ms = n->retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : n->retry_ms * 2;
    tell(n, NET_CONNECTING, code, text);
}

static void begin(struct net *n, long long now)
{
    struct addrinfo hints, *res = NULL;
    char port[8];
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    snprintf(port, sizeof port, "%d", n->cfg.port);
    if (getaddrinfo(n->cfg.host, port, &hints, &res) != 0 || !res) {
        retry(n, now, "unreachable", "Server not found");
        return;
    }
    memcpy(&n->addr, res->ai_addr, sizeof n->addr);
    freeaddrinfo(res);
    n->fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (n->fd < 0 || connect(n->fd, (struct sockaddr *)&n->addr, sizeof n->addr) < 0) {
        retry(n, now, "unreachable", "No route to server");
        return;
    }
    fcntl(n->fd, F_SETFL, O_NONBLOCK);
    n->step = S_SALT;
    n->deadline = now + STEP_MS * 1000LL;
    send_id(n, "RPTL");
    tell(n, NET_CONNECTING, NULL, NULL);
}

void net_start(struct net *n, const struct net_cfg *cfg, long long now)
{
    net_stop(n);
    n->cfg = *cfg;
    n->refused = 0;
    n->retry_ms = RETRY_FIRST_MS;
    begin(n, now);
}

void net_stop(struct net *n)
{
    if (n->fd >= 0 && n->step == S_UP) send_id(n, "RPTCL");
    close_sock(n);
    n->step = S_IDLE;
    if (n->link != NET_DOWN) tell(n, NET_DOWN, NULL, NULL);
}

int net_fd(const struct net *n) { return n->fd; }

static void send_config(struct net *n)
{
    char b[HB_CONFIG_LEN + 1];
    memcpy(b, "RPTC", 4);
    hb_put32((uint8_t *)b + 4, n->cfg.id);
    /* a network client: no frequencies, no power, both slots */
    snprintf(b + 8, sizeof b - 8, "%-8.8s%09u%09u%02u%02u%8.8s%9.9s%03d%-20.20s%-19.19s%c%-124.124s%-40.40s%-40.40s",
             n->cfg.callsign, 0u, 0u, 0u, (unsigned)n->cfg.colour_code, "0.0000", "0.0000", 0, "Yealink", "RadioHead app", '3',
             "", "t48-radio", "t48-radio");
    send_raw(n, b, HB_CONFIG_LEN);
}

static void up(struct net *n, long long now)
{
    n->step = S_UP;
    n->retry_ms = RETRY_FIRST_MS;
    n->last_pong = now;
    n->next_ping = now + PING_MS * 1000LL;
    tell(n, NET_UP, NULL, NULL);
}

void net_read(struct net *n, long long now)
{
    uint8_t p[512];
    for (;;) {
        if (n->fd < 0) return;
        ssize_t r = recv(n->fd, p, sizeof p, 0);
        if (r < 0) {
            if (errno == EAGAIN || errno == EINTR) return;
            /* ICMP port unreachable, and the like */
            int was_up = n->step == S_UP;
            retry(n, now, was_up ? "link_lost" : "unreachable", was_up ? "Link lost" : "No answer from server");
            return;
        }
        int len = (int)r;
        n->rx_packets++;
        if (hb_is(p, len, "DMRD")) {
            struct hb_dmrd d;
            if (n->step == S_UP && hb_dmrd_unpack(p, len, &d) == 0 && n->on_dmrd) n->on_dmrd(n->ctx, &d);
        } else if (hb_is(p, len, "MSTPONG")) {
            n->last_pong = now;
        } else if (hb_is(p, len, "MSTNAK")) {
            if (n->step == S_UP) {
                /* the master has forgotten us: log in again */
                close_sock(n);
                begin(n, now);
            } else {
                close_sock(n);
                n->step = S_REFUSED;
                n->refused = 1;
                tell(n, NET_DOWN, "login_refused", "Login refused");
            }
            return;
        } else if (hb_is(p, len, "MSTCL")) {
            retry(n, now, "link_lost", "Server closed the link");
            return;
        } else if (hb_is(p, len, "RPTACK")) {
            switch (n->step) {
            case S_SALT: {
                if (len < 10) break;
                uint8_t buf[4 + 64], digest[32], k[40];
                size_t pl = strlen(n->cfg.password);
                memcpy(buf, p + 6, 4);
                memcpy(buf + 4, n->cfg.password, pl);
                sha256(buf, 4 + pl, digest);
                memcpy(k, "RPTK", 4);
                hb_put32(k + 4, n->cfg.id);
                memcpy(k + 8, digest, 32);
                send_raw(n, k, sizeof k);
                n->step = S_AUTH;
                n->deadline = now + STEP_MS * 1000LL;
                break;
            }
            case S_AUTH:
                send_config(n);
                n->step = S_CONFIG;
                n->deadline = now + STEP_MS * 1000LL;
                break;
            case S_CONFIG:
                if (n->cfg.options[0]) {
                    char o[8 + sizeof n->cfg.options];
                    size_t ol = strlen(n->cfg.options);
                    memcpy(o, "RPTO", 4);
                    hb_put32((uint8_t *)o + 4, n->cfg.id);
                    memcpy(o + 8, n->cfg.options, ol);
                    send_raw(n, o, 8 + ol);
                    n->step = S_OPTIONS;
                    n->deadline = now + STEP_MS * 1000LL;
                } else {
                    up(n, now);
                }
                break;
            case S_OPTIONS:
                up(n, now);
                break;
            }
        }
    }
}

void net_tick(struct net *n, long long now)
{
    switch (n->step) {
    case S_SALT: case S_AUTH: case S_CONFIG: case S_OPTIONS:
        if (now >= n->deadline) retry(n, now, "unreachable", "No answer from server");
        break;
    case S_UP:
        if (now - n->last_pong > LOST_MS * 1000LL) { retry(n, now, "link_lost", "Link lost"); break; }
        if (now >= n->next_ping) {
            send_id(n, "RPTPING");
            n->next_ping = now + PING_MS * 1000LL;
        }
        break;
    case S_WAIT:
        if (now >= n->retry_at) begin(n, now);
        break;
    }
}

int net_send(struct net *n, struct hb_dmrd *d)
{
    uint8_t p[HB_DMRD_LEN];
    if (n->step != S_UP) return -1;
    d->repeater = n->cfg.id;
    d->seq = n->seq++;
    hb_dmrd_pack(d, p);
    send_raw(n, p, sizeof p);
    n->tx_packets++;
    return 0;
}
