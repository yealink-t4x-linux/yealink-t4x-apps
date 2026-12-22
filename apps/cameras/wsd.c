// SPDX-License-Identifier: AGPL-3.0-or-later
/* wsd: see wsd.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "wsd.h"

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* the text of the first element named local (any prefix), or "" */
static void elem(const char *xml, const char *local, char *out, size_t n)
{
    out[0] = 0;
    size_t ll = strlen(local);
    for (const char *p = xml; (p = strchr(p, '<')); p++) {
        const char *nm = p + 1, *ne = nm + strcspn(nm, " >/\t\r\n");
        const char *colon = memchr(nm, ':', (size_t)(ne - nm));
        const char *ln = colon ? colon + 1 : nm;
        if (*nm == '/' || (size_t)(ne - ln) != ll || memcmp(ln, local, ll)) continue;
        const char *gt = strchr(ne, '>');
        if (!gt || gt[-1] == '/') return;
        const char *lt = strchr(gt + 1, '<');
        size_t len = lt ? (size_t)(lt - gt - 1) : strlen(gt + 1);
        snprintf(out, n, "%.*s", (int)len, gt + 1);
        return;
    }
}

static void pct(char *s)
{
    char *o = s;
    for (; *s; s++) {
        unsigned v;
        if (*s == '%' && sscanf(s + 1, "%2x", &v) == 1) { *o++ = (char)v; s += 2; }
        else *o++ = *s;
    }
    *o = 0;
}

/* the value after an ONVIF scope's prefix, e.g. onvif://www.onvif.org/name/ */
static void scope(const char *scopes, const char *prefix, char *out, size_t n)
{
    out[0] = 0;
    const char *p = strstr(scopes, prefix);
    if (!p) return;
    p += strlen(prefix);
    snprintf(out, n, "%.*s", (int)strcspn(p, " \t\r\n"), p);
    pct(out);
}

int wsd_parse(const char *xml, struct found_cam *out)
{
    char types[256], xaddrs[512], scopes[1536];
    memset(out, 0, sizeof *out);
    if (!strstr(xml, "ProbeMatch")) return -1;
    elem(xml, "Types", types, sizeof types);
    elem(xml, "XAddrs", xaddrs, sizeof xaddrs);
    elem(xml, "Scopes", scopes, sizeof scopes);
    if (!strstr(types, "NetworkVideoTransmitter") || strstr(scopes, "onvif://www.onvif.org/type/NVR")) return -1;
    /* the first http:// address of those it gives */
    for (char *p = xaddrs; *p;) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        size_t l = strcspn(p, " \t\r\n");
        if (!l) break;
        if (!strncmp(p, "http://", 7) && !out->onvif[0]) snprintf(out->onvif, sizeof out->onvif, "%.*s", (int)l, p);
        p += l;
    }
    if (!out->onvif[0]) return -1;
    const char *h = out->onvif + 7;
    size_t hl = strcspn(h, ":/");
    if (*h == '[') hl = strcspn(h, "]") + 1;
    snprintf(out->host, sizeof out->host, "%.*s", (int)hl, h);
    scope(scopes, "onvif://www.onvif.org/name/", out->name, sizeof out->name);
    /* a name every camera of a make gives (Reolink's "IPC" and "IPC-BO") says nothing */
    if (!strcasecmp(out->name, "IPC") || !strncasecmp(out->name, "IPC-", 4) || !strcasecmp(out->name, out->model)) out->name[0] = 0;
    scope(scopes, "onvif://www.onvif.org/hardware/", out->model, sizeof out->model);
    /* an NVR says so in its model, if not in a scope */
    if (!strncasecmp(out->model, "RLN", 3) || strcasestr(out->model, "NVR")) return -1;
    return 0;
}

int wsd_probe(int ms, struct found_cam *out, int max)
{
    char msg[1100], buf[16384], uuid[40];
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(3702)};
    inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
    const char *alt = getenv("CCTV_WSD_TO");
    if (alt && *alt) {
        char host[64];
        int port = 0;
        if (sscanf(alt, "%63[^:]:%d", host, &port) == 2 && inet_pton(AF_INET, host, &to.sin_addr) == 1) to.sin_port = htons((uint16_t)port);
    }
    unsigned r[4];
    FILE *ur = fopen("/dev/urandom", "rb");
    if (!ur || fread(r, sizeof r, 1, ur) != 1) for (int i = 0; i < 4; i++) r[i] = (unsigned)rand() ^ (unsigned)now_ms();
    if (ur) fclose(ur);
    snprintf(uuid, sizeof uuid, "%08x-%04x-4%03x-8%03x-%04x%08x", r[0], r[1] & 0xffff, r[1] >> 20, r[2] & 0xfff, r[2] >> 16, r[3]);
    int ml = snprintf(msg, sizeof msg,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" xmlns:a=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\""
        " xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\">"
        "<s:Header><a:Action s:mustUnderstand=\"1\">http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</a:Action>"
        "<a:MessageID>uuid:%s</a:MessageID><a:ReplyTo><a:Address>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous"
        "</a:Address></a:ReplyTo><a:To s:mustUnderstand=\"1\">urn:schemas-xmlsoap-org:ws:2005:04:discovery</a:To></s:Header>"
        "<s:Body><d:Probe><d:Types>dn:NetworkVideoTransmitter</d:Types></d:Probe></s:Body></s:Envelope>", uuid);
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    unsigned char ttl = 1;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    /* twice, as UDP may lose one (SOAP-over-UDP repeats) */
    int sent = 0;
    for (int i = 0; i < 2; i++) sent += sendto(s, msg, (size_t)ml, 0, (struct sockaddr *)&to, sizeof to) == ml;
    if (!sent) { close(s); return -1; }
    int n = 0;
    long long end = now_ms() + ms;
    for (long long left; (left = end - now_ms()) > 0;) {
        struct pollfd pf = {s, POLLIN, 0};
        if (poll(&pf, 1, (int)left) <= 0) continue;
        ssize_t k = recv(s, buf, sizeof buf - 1, 0);
        if (k <= 0) continue;
        buf[k] = 0;
        struct found_cam f;
        if (wsd_parse(buf, &f) < 0) continue;
        int dup = 0;
        for (int i = 0; i < n; i++) dup |= !strcmp(out[i].host, f.host);
        if (!dup && n < max) out[n++] = f;
    }
    close(s);
    return n;
}
