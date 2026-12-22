// SPDX-License-Identifier: AGPL-3.0-or-later
/* net: the network client device: logs in to a DMR master with the homebrew
 * protocol (homebrew.h), keeps the link up, and carries DMRD packets.
 * Non-blocking but for looking up the host name. */
#ifndef RADIO_NET_H
#define RADIO_NET_H
#include <netinet/in.h>
#include <stdint.h>
#include "homebrew.h"

enum net_link { NET_DOWN, NET_CONNECTING, NET_UP };

struct net_cfg {
    char host[64];
    int port;
    char password[64];
    uint32_t id;                 /* the station's DMR id, or a hotspot id made from it */
    char callsign[16];
    int colour_code;
    char options[128];           /* sent as RPTO when not empty */
};

struct net;
typedef void (*net_link_fn)(void *ctx, enum net_link link, const char *code, const char *text);
typedef void (*net_dmrd_fn)(void *ctx, const struct hb_dmrd *d);

struct net {
    struct net_cfg cfg;
    int fd;
    int step;                    /* where the login is */
    enum net_link link;
    struct sockaddr_in addr;
    uint8_t salt[4];
    long long deadline, next_ping, last_pong, retry_at;
    int retry_ms;
    int refused;                 /* the login was refused: no retries until started again */
    uint8_t seq;
    unsigned long rx_packets, tx_packets;
    net_link_fn on_link;
    net_dmrd_fn on_dmrd;
    void *ctx;
};

void net_init(struct net *n);
void net_start(struct net *n, const struct net_cfg *cfg, long long now_us);
void net_stop(struct net *n);
int net_fd(const struct net *n);          /* -1 while there is no socket */
void net_read(struct net *n, long long now_us);
void net_tick(struct net *n, long long now_us);
/* Send a DMRD packet: the repeater id and sequence are filled in. 0, or -1 if the link is not up. */
int net_send(struct net *n, struct hb_dmrd *d);
#endif
