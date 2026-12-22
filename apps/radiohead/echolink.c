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
#include "md5.h"

/* The times, in the client below: an addressing server request or the proxy's
 * greeting, 10 s; asking a node for a QSO, again each 5 s, three times; SDES and
 * station information to the peer each 10 s; nothing from it for 60 s, the QSO
 * is lost; logged in again each 5 minutes (a login lasts about 7); PING to the
 * addressing server each 30 s while waiting for calls; tried again after 5 s,
 * doubling to 2 minutes, and a node not logged in no sooner than a minute. */
#define VERSION "T48 RadioHead"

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
        } else if (type == 3) {
            text_copy(who->addr, sizeof who->addr, v, n);   /* an OPEN's station; others say CALLSIGN */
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

int el_ping_pack(uint8_t *out, int cap, const char *callsign)
{
    int n = 16;
    if (item(out, &n, cap, 1, callsign, (int)strlen(callsign)) < 0 || item(out, &n, cap, 2, "", 0) < 0 ||
        item(out, &n, cap, 3, "", 0) < 0 || item(out, &n, cap, 4, "", 0) < 0 || item(out, &n, cap, 5, "PING", 4) < 0 ||
        item(out, &n, cap, 6, "", 0) < 0 || port_items(out, &n, cap) < 0)
        return -1;
    return sdes_finish(out, n, 0);
}

int el_over_pack(uint8_t *out, uint32_t ssrc)
{
    /* an empty receiver report, and an application block "OVER" (K1RFD) */
    out[0] = 0xC0; out[1] = 0xC9;
    put16(out + 2, 1);
    put32(out + 4, ssrc);
    out[8] = 0xE1; out[9] = 0xCC;
    put16(out + 10, 2);
    put32(out + 12, ssrc);
    memcpy(out + 16, "OVER", 4);
    return 20;
}

/* ---------- the addressing server's newer messages ---------- */

int el_login_ext_pack(char *out, int cap, const char *callsign, const char *status, const char *version,
                      const char *location, const char *hhmm, const char *sw_tag, const char *hashed)
{
    char call[32], loc[32];
    int k = 0, o = 0;
    for (; callsign[k] && k < (int)sizeof call - 1; k++) call[k] = callsign[k] >= 'a' && callsign[k] <= 'z' ? (char)(callsign[k] - 32) : callsign[k];
    call[k] = 0;
    for (k = 0; location[k] && o < 30; k++) if (location[k] >= 32 && location[k] < 127) loc[o++] = location[k];   /* ASCII, up to 30 */
    loc[o] = 0;
    /* name: value lines, a blank line at the end (MicroLink's captures of the EchoLink client) */
    int n = snprintf(out, (size_t)cap,
                     "-LOGIN\ncallsign: %s\nstatus: %s\nrtp-port: %d\nrtcp-port: %d\nclient-version: %s\nlocation: %s\n"
                     "local-time: %.5s\nsw-tag: %.22s\n%s%s%s\n",
                     call, status, EL_PORT, EL_PORT + 1, version, loc, hhmm, sw_tag, hashed ? "hashed-password: " : "",
                     hashed ? hashed : "", hashed ? "\n" : "");
    return n < 0 || n >= cap ? -1 : n;
}

void el_hash_password(const char *password, const char *challenge, char out[33])
{
    char s[160];
    uint8_t d[16];
    int k = 0;
    for (; password[k] && k < 100; k++) s[k] = password[k] >= 'a' && password[k] <= 'z' ? (char)(password[k] - 32) : password[k];
    int n = k + snprintf(s + k, sizeof s - (size_t)k, "%.50s", challenge);
    md5(s, (size_t)n, d);
    for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
}

/* the value of "name: value" in an answer, or 0 */
static int field(const char *p, int len, const char *name, char *out, int n)
{
    int nl = (int)strlen(name);
    for (int i = 0; i + nl + 2 <= len; i++) {
        if ((i && p[i - 1] != '\n') || memcmp(p + i, name, (size_t)nl) || p[i + nl] != ':') continue;
        int s = i + nl + 1, k = 0;
        while (s < len && p[s] == ' ') s++;
        while (s < len && p[s] != '\n' && p[s] != '\r' && k + 1 < n) out[k++] = p[s++];
        out[k] = 0;
        return 1;
    }
    return 0;
}

enum el_login el_login_result(const char *p, int len, char *value, int vn)
{
    char r[32];
    value[0] = 0;
    if (len < 12 || memcmp(p, "LOGIN-RESULT", 12) || !field(p, len, "result", r, sizeof r)) return EL_LOGIN_BAD;
    if (!strcmp(r, "success")) return EL_LOGIN_OK;
    if (!strcmp(r, "challenge")) return field(p, len, "challenge", value, vn) && value[0] ? EL_LOGIN_CHALLENGE : EL_LOGIN_BAD;
    snprintf(value, (size_t)vn, "%s", r);
    return EL_LOGIN_REFUSED;
}

int el_verify_pack(char *out, int cap, const char *callsign, const char *ip)
{
    int n = snprintf(out, (size_t)cap, "v%s\r%s\r", callsign, ip);
    return n < 0 || n >= cap ? -1 : n;
}

/* ---------- an EchoLink proxy ---------- */

int el_px_auth(uint8_t *out, int cap, const char *callsign, const char *password, const uint8_t nonce[8])
{
    uint8_t s[80];
    int cl = (int)strlen(callsign), pl = (int)strlen(password);
    if (cl + 1 + 16 > cap || pl > 64) return -1;
    memcpy(out, callsign, (size_t)cl);
    out[cl] = '\n';
    memcpy(s, password, (size_t)pl);
    memcpy(s + pl, nonce, 8);
    md5(s, (size_t)pl + 8, out + cl + 1);
    return cl + 1 + 16;
}

/* little-endian length; the address as its four bytes in order */
int el_px_pack(uint8_t *out, int cap, int type, struct in_addr ip, const void *data, int len)
{
    if (EL_PX_HEAD + len > cap) return -1;
    out[0] = (uint8_t)type;
    memcpy(out + 1, &ip.s_addr, 4);
    for (int i = 0; i < 4; i++) out[5 + i] = (uint8_t)((uint32_t)len >> (8 * i));
    if (len) memcpy(out + EL_PX_HEAD, data, (size_t)len);
    return EL_PX_HEAD + len;
}

int el_px_unpack(const uint8_t *p, int len, int max, int *type, struct in_addr *ip, const uint8_t **data, int *dlen)
{
    if (len < EL_PX_HEAD) return 0;
    uint32_t n = (uint32_t)p[5] | (uint32_t)p[6] << 8 | (uint32_t)p[7] << 16 | (uint32_t)p[8] << 24;
    if (n > (uint32_t)max) return -1;
    if ((uint32_t)len < EL_PX_HEAD + n) return 0;
    *type = p[0];
    memcpy(&ip->s_addr, p + 1, 4);
    *data = p + EL_PX_HEAD;
    *dlen = (int)n;
    return EL_PX_HEAD + (int)n;
}

/* ---------- EchoLink's public proxies ---------- */

/* a cell's text, without tags, &nbsp; and the spaces round it */
static void cell_text(const char *a, const char *b, char *out, int n)
{
    int o = 0, tag = 0;
    for (const char *p = a; p < b && o < n - 1; p++) {
        if (*p == '<') { tag = 1; continue; }
        if (*p == '>') { tag = 0; continue; }
        if (tag) continue;
        if (!strncmp(p, "&nbsp;", 6)) { out[o++] = ' '; p += 5; continue; }
        out[o++] = *p == '\t' || *p == '\r' || *p == '\n' ? ' ' : *p;
    }
    out[o] = 0;
    while (o && out[o - 1] == ' ') out[--o] = 0;
    int s = 0;
    while (out[s] == ' ') s++;
    if (s) memmove(out, out + s, (size_t)(o - s + 1));
}

int el_proxy_parse(const char *html, struct el_proxy *out, int max)
{
    int k = 0;
    const char *p = html;
    while (k < max && (p = strstr(p, "<tr")) != NULL) {
        const char *end = strstr(p + 3, "</tr>");
        if (!end) break;
        char cells[5][80];
        int nc = 0;
        const char *c = p;
        while (nc < 5 && (c = strstr(c, "<td")) != NULL && c < end) {
            const char *s = strchr(c, '>'), *e = strstr(c, "</td>");
            if (!s || !e || e > end) break;
            cell_text(s + 1, e, cells[nc++], (int)sizeof cells[0]);
            c = e + 5;
        }
        p = end + 5;
        if (nc < 5 || strcmp(cells[4], "Ready")) continue;
        long port = strtol(cells[2], NULL, 10);
        if (port < 1 || port > 65535 || !cells[1][0] || strlen(cells[1]) >= sizeof out[0].host || strchr(cells[1], ' ')) continue;
        struct el_proxy *x = &out[k++];
        snprintf(x->name, sizeof x->name, "%s", cells[0]);
        snprintf(x->host, sizeof x->host, "%s", cells[1]);
        x->port = (int)port;
    }
    return k;
}

/* ---------- the client ---------- */

enum { S_IDLE, S_PROXY, S_LOGIN, S_LOOKUP, S_CALL, S_UP, S_LISTEN, S_WAIT, S_REFUSED };
enum { R_NONE, R_LOGIN, R_LOOKUP, R_VERIFY };
enum { THEN_NONE, THEN_LOOKUP, THEN_LISTEN };
enum { PX_NONE, PX_CONNECTING, PX_NONCE, PX_UP };

static long long mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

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

static int proxied(const struct elnet *n) { return n->cfg.proxy_host[0] != 0; }

const struct el_proxy *elnet_public_proxy(const struct elnet *n)
{
    return n->cfg.proxy_auto && n->cfg.nproxies ? &n->cfg.proxies[n->pi] : NULL;
}

static void use_proxy(struct elnet *n)
{
    const struct el_proxy *x = &n->cfg.proxies[n->pi];
    snprintf(n->cfg.proxy_host, sizeof n->cfg.proxy_host, "%s", x->host);
    n->cfg.proxy_port = x->port;
    snprintf(n->cfg.proxy_password, sizeof n->cfg.proxy_password, "%s", EL_PROXY_PUBLIC);
}

static void begin(struct elnet *n, long long now);

/* A public proxy failed before it took us: the next, at once, while there are untried
 * ones. 1 if it is being tried; 0 when every one has failed, to wait and try again */
static int next_proxy(struct elnet *n, long long now, const char *why)
{
    if (!n->cfg.proxy_auto || n->cfg.nproxies < 2 || ++n->ptried >= n->cfg.nproxies) return 0;
    char t[96];
    snprintf(t, sizeof t, "%s: trying %s", why, n->cfg.proxies[(n->pi + 1) % n->cfg.nproxies].name);
    n->pi = (n->pi + 1) % n->cfg.nproxies;
    use_proxy(n);
    tell(n, NET_CONNECTING, "echolink.proxy_next", t);
    begin(n, now);
    return 1;
}

void elnet_init(struct elnet *n)
{
    memset(n, 0, sizeof *n);
    n->rtp = n->rtcp = n->tcp = n->px = -1;
}

/* ---- the proxy's connection ---- */

static void px_flush(struct elnet *n)
{
    while (n->px >= 0 && n->pxoutn > 0) {
        ssize_t w = send(n->px, n->pxout, (size_t)n->pxoutn, MSG_NOSIGNAL);
        if (w <= 0) return;   /* the rest when it can take it; an error shows when reading */
        memmove(n->pxout, n->pxout + w, (size_t)(n->pxoutn - (int)w));
        n->pxoutn -= (int)w;
    }
}

static int px_send(struct elnet *n, int type, struct in_addr ip, const void *data, int len)
{
    if (n->px < 0 || n->px_state != PX_UP) return -1;
    int k = el_px_pack(n->pxout + n->pxoutn, (int)sizeof n->pxout - n->pxoutn, type, ip, data, len);
    if (k < 0) return -1;   /* the proxy is not keeping up: this one is dropped */
    n->pxoutn += k;
    px_flush(n);
    return 0;
}

static void px_close(struct elnet *n)
{
    close_fd(&n->px);
    n->px_state = PX_NONE;
    n->pxinn = n->pxoutn = 0;
}

/* ---- UDP, direct or through the proxy ---- */

/* to ip's RTP port (ctl 0) or RTCP port (ctl 1); from_rtp: from our RTP port even so */
static void udp_out(struct elnet *n, int ctl, struct in_addr ip, int base, const void *p, int len, int from_rtp)
{
    if (proxied(n)) {
        if (px_send(n, ctl ? EL_PX_UDP_CONTROL : EL_PX_UDP_DATA, ip, p, len) == 0) n->tx_packets++;
        return;
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr = ip;
    a.sin_port = htons((uint16_t)(base + ctl));
    int fd = ctl && !from_rtp ? n->rtcp : n->rtp;
    if (fd >= 0 && sendto(fd, p, (size_t)len, 0, (struct sockaddr *)&a, sizeof a) > 0) n->tx_packets++;
}

static void to_peer(struct elnet *n, int ctl, const void *p, int len) { udp_out(n, ctl, n->peer, n->cfg.peer_port, p, len, 0); }

static void bye_to(struct elnet *n, struct in_addr ip)
{
    uint8_t b[28];
    el_bye_pack(b, n->ssrc);
    udp_out(n, 1, ip, n->cfg.peer_port, b, 28, 0);
}

/* ---- the addressing server's requests ---- */

static void req_close(struct elnet *n)
{
    close_fd(&n->tcp);
    if (proxied(n) && n->req_open) px_send(n, EL_PX_TCP_CLOSE, n->dir.sin_addr, NULL, 0);
    n->req_open = 0;
    n->req = R_NONE;
}

static int request(struct elnet *n, int req, const char *text, int len, long long now)
{
    req_close(n);
    if (len < 0 || len >= (int)sizeof n->tx) return -1;
    memcpy(n->tx, text, (size_t)len);
    n->txn = len;
    n->txoff = 0;
    n->rxn = 0;
    n->req_deadline = now + 10000000LL;
    if (proxied(n)) {
        /* the proxy opens the connection, says how it went, then carries it */
        if (px_send(n, EL_PX_TCP_OPEN, n->dir.sin_addr, NULL, 0) < 0) return -1;
        n->req_open = 1;
    } else {
        n->tcp = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (n->tcp < 0) return -1;
        if (connect(n->tcp, (struct sockaddr *)&n->dir, sizeof n->dir) < 0 && errno != EINPROGRESS) { close_fd(&n->tcp); return -1; }
    }
    n->req = req;
    return 0;
}

static void hhmm(char out[6])
{
    time_t t = time(NULL);
    struct tm tm;
    strftime(out, 6, "%H:%M", localtime_r(&t, &tm));
}

/* a tag for this station, the same each time, as the EchoLink client sends one */
static void sw_tag(const struct elnet *n, char out[23])
{
    uint8_t d[16];
    md5(n->cfg.callsign, strlen(n->cfg.callsign), d);
    snprintf(out, 23, "T48R-%02x%02x%02x%02x%02x%02x%02x%02x", d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
}

/* a login saying status; then what to do once in. hashed: the answer to a challenge */
static int login_send(struct elnet *n, const char *hashed, long long now)
{
    char b[700], hm[6], tag[23];
    int len;
    hhmm(hm);
    if (n->cfg.plain_login) {
        len = el_login_pack(b, sizeof b, n->cfg.callsign, n->cfg.password, n->login_status, hm, n->cfg.location);
    } else {
        sw_tag(n, tag);
        len = el_login_ext_pack(b, sizeof b, n->cfg.callsign, n->login_status, VERSION, n->cfg.location, hm, tag, hashed);
    }
    n->req_stage = hashed ? 2 : 1;
    return request(n, R_LOGIN, b, len, now);
}

static int login(struct elnet *n, const char *status, int then, long long now)
{
    snprintf(n->login_status, sizeof n->login_status, "%s", status);
    n->login_then = then;
    return login_send(n, NULL, now);
}

/* ---- states ---- */

static void retry(struct elnet *n, long long now, int at_least_ms, const char *code, const char *text)
{
    req_close(n);
    n->step = S_WAIT;
    int ms = n->retry_ms > at_least_ms ? n->retry_ms : at_least_ms;
    n->retry_at = now + ms * 1000LL;
    n->retry_ms = n->retry_ms * 2 > 120000 ? 120000 : n->retry_ms * 2;
    tell(n, NET_CONNECTING, code, text);
}

static void refuse(struct elnet *n, const char *code, const char *text)
{
    req_close(n);
    n->step = S_REFUSED;
    tell(n, NET_DOWN, code, text);
}

/* logged in, no QSO: answer stations that call, and keep a way in open for them */
static void listen_(struct elnet *n, long long now)
{
    n->step = S_LISTEN;
    n->incoming = 0;
    n->peer.s_addr = 0;
    n->next_ping = now;
    snprintf(n->want_status, sizeof n->want_status, "%s", n->cfg.accept_calls ? "ONLINE" : "BUSY");
    tell(n, NET_DOWN, EL_LISTENING, n->cfg.accept_calls ? "Waiting for calls" : "No node");
}

static void udp_close(struct elnet *n)
{
    close_fd(&n->rtp);
    close_fd(&n->rtcp);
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

static int resolve(const char *host, int port, int type, struct sockaddr_in *out)
{
    struct addrinfo hints, *res = NULL;
    char p[8];
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = type;
    snprintf(p, sizeof p, "%d", port);
    if (getaddrinfo(host, p, &hints, &res) != 0 || !res) return -1;
    memcpy(out, res->ai_addr, sizeof *out);
    freeaddrinfo(res);
    return 0;
}

/* logged in to the proxy, or with no proxy: log in to the addressing server */
static void start_login(struct elnet *n, long long now)
{
    int to_node = n->cfg.node[0] != 0;
    const char *status = to_node || !n->cfg.accept_calls ? "BUSY" : "ONLINE";
    snprintf(n->want_status, sizeof n->want_status, "%s", status);
    if (login(n, status, to_node ? THEN_LOOKUP : THEN_LISTEN, now) < 0) { retry(n, now, 0, "unreachable", "No route to server"); return; }
    n->step = S_LOGIN;
    tell(n, NET_CONNECTING, NULL, NULL);
}

static void begin(struct elnet *n, long long now)
{
    req_close(n);
    px_close(n);
    if (resolve(n->cfg.host, n->cfg.port, SOCK_STREAM, &n->dir) < 0) { retry(n, now, 0, "unreachable", "Server not found"); return; }
    if (proxied(n)) {
        struct sockaddr_in a;
        udp_close(n);   /* the proxy carries both ports */
        if (resolve(n->cfg.proxy_host, n->cfg.proxy_port, SOCK_STREAM, &a) < 0) {
            if (!next_proxy(n, now, "Proxy not found")) retry(n, now, 0, "unreachable", "Proxy not found");
            return;
        }
        n->px = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (n->px < 0 || (connect(n->px, (struct sockaddr *)&a, sizeof a) < 0 && errno != EINPROGRESS)) {
            px_close(n);
            if (!next_proxy(n, now, "No route to proxy")) retry(n, now, 0, "unreachable", "No route to proxy");
            return;
        }
        n->px_state = PX_CONNECTING;
        n->step = S_PROXY;
        n->deadline = now + 10000000LL;
        tell(n, NET_CONNECTING, NULL, NULL);
        return;
    }
    if (n->rtp < 0) n->rtp = udp_bind(n->cfg.rtp_port);
    if (n->rtcp < 0) n->rtcp = udp_bind(n->cfg.rtp_port + 1);
    if (n->rtp < 0 || n->rtcp < 0) {
        char t[48];
        udp_close(n);
        snprintf(t, sizeof t, "Port %d or %d in use", n->cfg.rtp_port, n->cfg.rtp_port + 1);
        refuse(n, "echolink.port_in_use", t);
        return;
    }
    start_login(n, now);
}

void elnet_start(struct elnet *n, const struct elnet_cfg *cfg, long long now)
{
    elnet_stop(n);
    n->cfg = *cfg;
    if (!n->cfg.port) n->cfg.port = EL_DIR_PORT;
    if (!n->cfg.rtp_port) n->cfg.rtp_port = EL_PORT;
    if (!n->cfg.peer_port) n->cfg.peer_port = EL_PORT;
    if (!n->cfg.proxy_port) n->cfg.proxy_port = EL_PROXY_PORT;
    if (n->cfg.proxy_auto) {
        /* the nearest few first, one of them at random, so not everyone near takes the same */
        if (n->cfg.nproxies > EL_PROXIES) n->cfg.nproxies = EL_PROXIES;
        n->cfg.proxy_host[0] = 0;
        n->ptried = 0;
        if (n->cfg.nproxies) {
            int few = n->cfg.nproxies < 5 ? n->cfg.nproxies : 5;
            n->pi = (int)(((unsigned)(now / 1000) ^ (unsigned)getpid()) % (unsigned)few);
            use_proxy(n);
        }
    }
    n->retry_ms = 5000;
    n->logged_in = 0;
    if (!cfg->callsign[0] || !cfg->password[0]) { refuse(n, "login_refused", "No EchoLink callsign or password"); return; }
    begin(n, now);
}

/* who we are, to the peer: SDES on its RTCP port, and our station information on its RTP port */
static void keep(struct elnet *n, int both)
{
    uint8_t b[600];
    char info[256];
    int len = el_sdes_pack(b, sizeof b, n->cfg.callsign, n->cfg.name, n->ssrc, VERSION);
    if (len > 0) {
        /* the first time from both our ports, so a router lets the answers in on each */
        if (both && !proxied(n)) udp_out(n, 1, n->peer, n->cfg.peer_port, b, len, 1);
        to_peer(n, 1, b, len);
    }
    snprintf(info, sizeof info, "\r%s\r%s\r%s\r%s\r", n->cfg.callsign, n->cfg.name, n->cfg.location, VERSION);
    len = el_info_pack(b, sizeof b, info, n->ssrc);
    if (len > 0) to_peer(n, 0, b, len);
}

void elnet_stop(struct elnet *n)
{
    if (n->step == S_UP || n->step == S_CALL) bye_to(n, n->peer);
    udp_close(n);
    int was = n->step;
    req_close(n);
    n->step = S_IDLE;
    /* logged in: say OFF, finished by elnet_events() if the app keeps going; the proxy stays for it */
    if (was != S_IDLE && was != S_REFUSED && n->logged_in) login(n, "OFF", THEN_NONE, mono_us());
    if (n->req == R_NONE) px_close(n);
    n->logged_in = 0;
    if (n->link != NET_DOWN) tell(n, NET_DOWN, NULL, NULL);
}

void elnet_disconnect(struct elnet *n, long long now)
{
    n->cfg.node[0] = 0;
    if (n->step == S_UP || n->step == S_CALL) {
        bye_to(n, n->peer);
        listen_(n, now);
    } else if (n->logged_in && (n->step == S_LOOKUP || n->step == S_WAIT)) {
        req_close(n);
        listen_(n, now);
    } else if (n->step != S_LISTEN) {
        struct elnet_cfg c = n->cfg;
        elnet_start(n, &c, now);
    }
}

int elnet_poll(const struct elnet *n, struct pollfd *p)
{
    int k = 0;
    if (n->rtp >= 0) p[k++] = (struct pollfd){n->rtp, POLLIN, 0};
    if (n->rtcp >= 0) p[k++] = (struct pollfd){n->rtcp, POLLIN, 0};
    if (n->tcp >= 0) p[k++] = (struct pollfd){n->tcp, (short)(n->txoff < n->txn ? POLLOUT : POLLIN), 0};
    if (n->px >= 0) p[k++] = (struct pollfd){n->px, (short)(POLLIN | (n->px_state == PX_CONNECTING || n->pxoutn ? POLLOUT : 0)), 0};
    return k;
}

static void up(struct elnet *n, long long now)
{
    n->step = S_UP;
    n->retry_ms = 5000;
    n->next_keep = now + 10000000LL;
    snprintf(n->want_status, sizeof n->want_status, "BUSY");
    tell(n, NET_UP, NULL, NULL);
}

/* the node is at ip: ask the addressing server to tell it (for one behind a
 * router), then say hello from both our ports */
static void call_node(struct elnet *n, const char *ip, long long now)
{
    uint8_t b[256];
    inet_pton(AF_INET, ip, &n->peer);
    int len = el_open_pack(b, sizeof b, n->cfg.callsign, ip);
    if (len > 0) udp_out(n, 1, n->dir.sin_addr, EL_PORT, b, len, 0);
    n->ssrc = (uint32_t)rand() ^ (uint32_t)now;
    n->seq = 0;
    n->tries = 1;
    n->incoming = 0;
    n->step = S_CALL;
    n->deadline = now + 5000000LL;
    n->last_rx = now;
    keep(n, 1);
}

/* a station that called us is logged in: the QSO is up */
static void accept_caller(struct elnet *n, long long now)
{
    n->peer = n->caller;
    n->who = n->caller_who;
    n->ssrc = (uint32_t)rand() ^ (uint32_t)now;
    n->seq = 0;
    n->incoming = 1;
    n->last_rx = now;
    keep(n, 1);
    if (n->on_caller) n->on_caller(n->ctx, n->who.callsign, n->who.name, 1, NULL);   /* who, before the link is up */
    up(n, now);
}

static const char *refused_why(const char *r)
{
    return !strcmp(r, "bad-password") ? "EchoLink password refused" : !strcmp(r, "barred") ? "Barred from EchoLink"
         : !strcmp(r, "not-validated") ? "Callsign not validated by EchoLink" : "EchoLink login refused";
}

static void logged_in(struct elnet *n, long long now)
{
    if (!strcmp(n->login_status, "OFF")) return;
    n->logged_in = 1;
    n->ptried = 0;
    n->retry_at = 0;
    n->deadline_login = now + 5 * 60000000LL;   /* a login lasts about 7 minutes: again in 5 */
    if (n->login_then == THEN_LOOKUP && n->step == S_LOGIN) {
        char b[64];
        int len = snprintf(b, sizeof b, "V%s\n", n->cfg.node);
        if (request(n, R_LOOKUP, b, len, now) < 0) { retry(n, now, 0, "unreachable", "No route to server"); return; }
        n->step = S_LOOKUP;
    } else if (n->login_then == THEN_LISTEN && n->step == S_LOGIN) {
        listen_(n, now);
    }
}

static void req_done(struct elnet *n, long long now)
{
    int req = n->req, r, node;
    char ip[32], v[64];
    n->rx[n->rxn] = 0;
    n->req_open = 0;   /* the server closed it */
    req_close(n);
    switch (req) {
    case R_LOGIN:
        if (n->cfg.plain_login) {
            if (!strncmp(n->rx, "OK", 2)) { logged_in(n, now); break; }
            if (n->step == S_LOGIN) refuse(n, "login_refused", "EchoLink login refused");
            break;
        }
        switch (el_login_result(n->rx, n->rxn, v, sizeof v)) {
        case EL_LOGIN_CHALLENGE:
            if (n->req_stage == 1) {
                char h[33];
                snprintf(n->challenge, sizeof n->challenge, "%s", v);
                el_hash_password(n->cfg.password, n->challenge, h);
                if (login_send(n, h, now) < 0 && n->step == S_LOGIN) retry(n, now, 0, "unreachable", "No route to server");
                break;
            }
            if (n->step == S_LOGIN) retry(n, now, 0, "unreachable", "Bad answer from server");
            break;
        case EL_LOGIN_OK:
            logged_in(n, now);
            break;
        case EL_LOGIN_REFUSED:
            if (n->step == S_LOGIN) refuse(n, "login_refused", refused_why(v));   /* a refused refresh: the next one says */
            break;
        default:
            if (n->step == S_LOGIN) retry(n, now, 0, "unreachable", "Bad answer from server");
        }
        break;
    case R_LOOKUP:
        r = el_lookup_parse(n->rx, n->rxn, ip, sizeof ip, &node);
        if (r == 1) call_node(n, ip, now);
        else if (r == 0) retry(n, now, 60000, "echolink.node_offline", "Node not online");
        else retry(n, now, 0, "unreachable", "Bad answer from server");
        break;
    case R_VERIFY:
        inet_ntop(AF_INET, &n->caller, ip, sizeof ip);
        if (n->step == S_LISTEN && n->rx[0] == '1') accept_caller(n, now);
        else {
            /* not logged in from there, or we are busy now: BYE */
            bye_to(n, n->caller);
            if (n->on_caller) n->on_caller(n->ctx, n->caller_who.callsign, n->caller_who.name, 0, "not logged in to EchoLink");
        }
        n->caller.s_addr = 0;
        break;
    }
}

static void req_fail(struct elnet *n, long long now)
{
    int req = n->req;
    req_close(n);
    if ((req == R_LOGIN && n->step == S_LOGIN) || (req == R_LOOKUP && n->step == S_LOOKUP)) retry(n, now, 0, "unreachable", "No answer from server");
    if (req == R_VERIFY) n->caller.s_addr = 0;   /* it will call again */
}

static void tcp_event(struct elnet *n, short ev, long long now)
{
    if (n->txoff < n->txn) {
        if (!(ev & (POLLOUT | POLLERR | POLLHUP))) return;
        ssize_t w = send(n->tcp, n->tx + n->txoff, (size_t)(n->txn - n->txoff), MSG_NOSIGNAL);
        if (w < 0) { if (errno != EAGAIN && errno != EINTR) req_fail(n, now); return; }
        n->txoff += (int)w;
        return;
    }
    for (;;) {
        ssize_t r = recv(n->tcp, n->rx + n->rxn, sizeof n->rx - 1 - (size_t)n->rxn, 0);
        if (r > 0) {
            n->rxn += (int)r;
            if (n->rxn >= (int)sizeof n->rx - 1) { req_done(n, now); return; }   /* more than any answer we ask for */
            continue;
        }
        if (r == 0) { req_done(n, now); return; }
        if (errno != EAGAIN && errno != EINTR) req_fail(n, now);
        return;
    }
}

/* ---- packets in, from wherever they came ---- */

static void rtcp_in(struct elnet *n, struct in_addr from, const uint8_t *p, int len, long long now)
{
    struct el_peer who;
    enum el_rtcp t = el_rtcp_parse(p, len, &who);
    if (t == EL_RTCP_BAD) return;
    if (from.s_addr == n->dir.sin_addr.s_addr && t == EL_RTCP_SDES && (!strcmp(who.note, "PING") || !strcmp(who.note, "OPEN"))) {
        /* the addressing server: our PING back, or OPEN for a station that wants us */
        struct in_addr c;
        if (!strcmp(who.note, "OPEN") && n->step == S_LISTEN && n->cfg.accept_calls && inet_pton(AF_INET, who.addr, &c) == 1) {
            uint8_t b[20];
            el_over_pack(b, n->ssrc);
            udp_out(n, 1, c, n->cfg.peer_port, b, 20, 0);
            udp_out(n, 0, c, n->cfg.peer_port, EL_MCAD, 4, 0);
        }
        return;
    }
    if ((n->step == S_CALL || n->step == S_UP) && from.s_addr == n->peer.s_addr) {
        n->rx_packets++;
        n->last_rx = now;
        if (t == EL_RTCP_SDES) {   /* a link or repeater says PING in its own: still its answer */
            n->who = who;
            if (n->step == S_CALL) {
                up(n, now);
                keep(n, 0);   /* as the EchoLink client does once the node answers: who we are, again */
            }
        } else if (t == EL_RTCP_BYE) {
            char text[48];
            snprintf(text, sizeof text, "%s ended the QSO", n->who.callsign[0] ? n->who.callsign : "The node");
            tell(n, NET_DOWN, "echolink.bye", text);
            listen_(n, now);   /* still logged in: wait for calls, or another node */
        }
        return;
    }
    /* another station calling us */
    if (t != EL_RTCP_SDES || !who.callsign[0] || !strcmp(who.note, "OPEN")) return;
    if (n->step == S_LISTEN && n->cfg.accept_calls) {
        char ip[32], b[96];
        if (n->req != R_NONE || n->caller.s_addr) return;   /* busy asking: it calls again in a few seconds */
        n->caller = from;
        n->caller_who = who;
        inet_ntop(AF_INET, &from, ip, sizeof ip);
        if (request(n, R_VERIFY, b, el_verify_pack(b, sizeof b, who.callsign, ip), now) < 0) n->caller.s_addr = 0;
        return;
    }
    /* in a QSO, or not answering: BYE */
    bye_to(n, from);
    if (n->on_caller) n->on_caller(n->ctx, who.callsign, who.name, 0, n->step == S_UP || n->step == S_CALL ? "in a QSO" : "not taking calls");
}

static void rtp_in(struct elnet *n, struct in_addr from, const uint8_t *p, int len, long long now)
{
    if (n->step != S_UP || from.s_addr != n->peer.s_addr) return;
    uint8_t gsm[EL_FRAMES][EL_GSM_BYTES];
    uint16_t seq;
    uint32_t ssrc;
    char text[EL_TEXT_MAX];
    n->rx_packets++;
    n->last_rx = now;
    if (el_audio_unpack(p, len, &seq, &ssrc, gsm) == 0) {
        if (ssrc != n->ssrc && n->on_audio) n->on_audio(n->ctx, gsm);   /* our own, come back round a loop: not played */
        return;
    }
    enum el_text k = el_text_parse(p, len, text, sizeof text);
    if (k != EL_TEXT_NONE && n->on_text) n->on_text(n->ctx, k, text);
}

static void udp_event(struct elnet *n, int fd, long long now)
{
    uint8_t p[1500];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t r = recvfrom(fd, p, sizeof p, 0, (struct sockaddr *)&from, &fl);
        if (r < 0) return;
        if (fd == n->rtcp) rtcp_in(n, from.sin_addr, p, (int)r, now);
        else rtp_in(n, from.sin_addr, p, (int)r, now);
        if (n->rtp < 0) return;   /* closed meanwhile */
    }
}

/* ---- the proxy's messages ---- */

static void px_lost(struct elnet *n, long long now, const char *text)
{
    px_close(n);
    n->req = R_NONE;
    n->req_open = 0;
    /* a public proxy that never took us: the next */
    if ((n->step == S_PROXY || (n->step == S_LOGIN && !n->logged_in)) && next_proxy(n, now, text)) return;
    if (n->step != S_IDLE && n->step != S_REFUSED) retry(n, now, 0, n->step == S_UP ? "link_lost" : "unreachable", text);
}

static void px_block(struct elnet *n, int type, struct in_addr ip, const uint8_t *d, int len, long long now)
{
    switch (type) {
    case EL_PX_TCP_STATUS: {
        uint32_t st = len == 4 ? (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24 : 1;
        if (n->req_open != 1) break;
        if (st) { n->req_open = 0; req_fail(n, now); break; }
        n->req_open = 2;
        px_send(n, EL_PX_TCP_DATA, n->dir.sin_addr, n->tx, n->txn);
        n->txoff = n->txn;
        break;
    }
    case EL_PX_TCP_DATA:
        if (n->req != R_NONE && n->rxn + len < (int)sizeof n->rx) { memcpy(n->rx + n->rxn, d, (size_t)len); n->rxn += len; }
        break;
    case EL_PX_TCP_CLOSE:
        if (n->req != R_NONE) req_done(n, now);
        break;
    case EL_PX_UDP_DATA:
        rtp_in(n, ip, d, len, now);
        break;
    case EL_PX_UDP_CONTROL:
        rtcp_in(n, ip, d, len, now);
        break;
    case EL_PX_SYSTEM:
        px_close(n);
        if (n->cfg.proxy_auto) {
            /* a public one busy or refusing: the next, or all of them again later */
            if (!next_proxy(n, now, "Proxy refused access")) retry(n, now, 0, "unreachable", "No public proxy took us");
            break;
        }
        refuse(n, "login_refused", len == 1 && d[0] == EL_PX_BAD_PASSWORD ? "Proxy password refused" : "Proxy refused access");
        break;
    }
}

static void px_event(struct elnet *n, short ev, long long now)
{
    if (n->px_state == PX_CONNECTING) {
        int err = 0;
        socklen_t el = sizeof err;
        if (!(ev & (POLLOUT | POLLERR | POLLHUP))) return;
        if (getsockopt(n->px, SOL_SOCKET, SO_ERROR, &err, &el) < 0 || err) { px_lost(n, now, "No answer from proxy"); return; }
        n->px_state = PX_NONCE;   /* it speaks first */
    }
    if (ev & POLLOUT) px_flush(n);
    if (!(ev & (POLLIN | POLLERR | POLLHUP))) return;
    for (;;) {
        ssize_t r = recv(n->px, n->pxin + n->pxinn, sizeof n->pxin - (size_t)n->pxinn, 0);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) { px_lost(n, now, "Proxy closed the connection"); return; }
        if (r < 0) break;
        n->pxinn += (int)r;
        if (n->pxinn == (int)sizeof n->pxin) break;
    }
    int at = 0;
    if (n->px_state == PX_NONCE) {
        uint8_t a[96];
        if (n->pxinn < 8) return;
        int len = el_px_auth(a, sizeof a, n->cfg.callsign, n->cfg.proxy_password, n->pxin);
        if (len < 0 || send(n->px, a, (size_t)len, MSG_NOSIGNAL) != len) { px_lost(n, now, "Proxy closed the connection"); return; }
        at = 8;
        n->px_state = PX_UP;
        if (n->step == S_PROXY) start_login(n, now);
    }
    while (n->px >= 0) {
        int type, dl;
        struct in_addr ip;
        const uint8_t *d;
        int k = el_px_unpack(n->pxin + at, n->pxinn - at, (int)sizeof n->pxin - EL_PX_HEAD, &type, &ip, &d, &dl);
        if (k < 0) { px_lost(n, now, "Bad message from proxy"); return; }
        if (k == 0) break;
        px_block(n, type, ip, d, dl, now);
        at += k;
    }
    if (n->px >= 0 && at) {
        memmove(n->pxin, n->pxin + at, (size_t)(n->pxinn - at));
        n->pxinn -= at;
    }
}

void elnet_events(struct elnet *n, const struct pollfd *p, int count, long long now)
{
    for (int i = 0; i < count; i++) {
        if (!p[i].revents || p[i].fd < 0) continue;
        if (p[i].fd == n->tcp) tcp_event(n, p[i].revents, now);
        else if (p[i].fd == n->px) px_event(n, p[i].revents, now);
        else if (p[i].fd == n->rtp || p[i].fd == n->rtcp) udp_event(n, p[i].fd, now);
    }
}

void elnet_tick(struct elnet *n, long long now)
{
    if (n->req != R_NONE && now >= n->req_deadline) req_fail(n, now);
    if (n->step == S_IDLE && n->req == R_NONE && n->px >= 0) px_close(n);   /* the OFF has gone */
    if (n->step == S_PROXY && now >= n->deadline) { px_lost(n, now, "No answer from proxy"); return; }
    switch (n->step) {
    case S_CALL:
        if (now < n->deadline) break;
        if (n->tries >= 3) { retry(n, now, 0, "unreachable", "No answer from node"); break; }
        n->tries++;
        n->deadline = now + 5000000LL;
        keep(n, 1);
        break;
    case S_UP:
        if (now - n->last_rx > 60000000LL) {
            if (n->incoming) { tell(n, NET_DOWN, "link_lost", "Link lost"); listen_(n, now); }
            else retry(n, now, 0, "link_lost", "Link lost");
            break;
        }
        if (now >= n->next_keep) {
            keep(n, 0);
            n->next_keep = now + 10000000LL;
        }
        break;
    case S_LISTEN:
        if (now >= n->next_ping && n->cfg.accept_calls) {
            uint8_t b[256];
            int len = el_ping_pack(b, sizeof b, n->cfg.callsign);
            if (len > 0) udp_out(n, 1, n->dir.sin_addr, EL_PORT, b, len, 0);
            n->next_ping = now + 30000000LL;
        }
        break;
    case S_WAIT:
        if (now >= n->retry_at) {
            n->ptried = 0;   /* every public proxy may be tried again */
            if (n->logged_in && n->cfg.node[0] && (proxied(n) ? n->px_state == PX_UP : n->rtp >= 0)) {
                /* still logged in: look the node up again */
                char b[64];
                int len = snprintf(b, sizeof b, "V%s\n", n->cfg.node);
                if (request(n, R_LOOKUP, b, len, now) < 0) { begin(n, now); break; }
                n->step = S_LOOKUP;
                tell(n, NET_CONNECTING, NULL, NULL);
            } else {
                begin(n, now);
            }
        }
        break;
    }
    /* logged in again before it lapses, or when the status should change; one request at a time */
    if ((n->step == S_UP || n->step == S_LISTEN || n->step == S_CALL) && n->req == R_NONE &&
        (now >= n->deadline_login || strcmp(n->login_status, n->want_status))) {
        n->deadline_login = now + 5 * 60000000LL;
        login(n, n->want_status, THEN_NONE, now);
    }
}

int elnet_busy(const struct elnet *n) { return n->req != R_NONE; }

int elnet_in_qso(const struct elnet *n) { return n->step == S_UP || n->step == S_CALL; }

int elnet_send_audio(struct elnet *n, const uint8_t gsm[EL_FRAMES][EL_GSM_BYTES])
{
    uint8_t p[EL_AUDIO_LEN];
    if (n->step != S_UP) return -1;
    el_audio_pack(p, n->seq++, n->ssrc, gsm);
    to_peer(n, 0, p, EL_AUDIO_LEN);
    return 0;
}
