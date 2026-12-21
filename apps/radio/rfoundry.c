// SPDX-License-Identifier: AGPL-3.0-or-later
/* rfoundry: a RadioFoundry radio on its serial host port (rfoundry.h). */
#include "rfoundry.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

/* ---------- IMA / DVI ADPCM ---------- */

static const int16_t ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767};
static const int8_t ima_index[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static int clamp16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
static int clamp_index(int i) { return i < 0 ? 0 : i > 88 ? 88 : i; }

/* one code's step: the predictor and index move as a decoder's do */
static void ima_apply(int *pred, int *index, int code)
{
    int step = ima_step[*index], vp = step >> 3;
    if (code & 4) vp += step;
    if (code & 2) vp += step >> 1;
    if (code & 1) vp += step >> 2;
    *pred = clamp16(code & 8 ? *pred - vp : *pred + vp);
    *index = clamp_index(*index + ima_index[code & 7]);
}

void rf_adpcm_encode(struct rf_adpcm *st, const int16_t *pcm, uint8_t out[RF_ADPCM_BYTES])
{
    out[0] = (uint8_t)(st->pred & 0xFF);
    out[1] = (uint8_t)((st->pred >> 8) & 0xFF);
    out[2] = (uint8_t)st->index;
    out[3] = 0;
    memset(out + 4, 0, 80);
    for (int i = 0; i < RF_SAMPLES; i++) {
        int diff = pcm[i] - st->pred, code = 0, step = ima_step[st->index];
        if (diff < 0) { code = 8; diff = -diff; }
        if (diff >= step) { code |= 4; diff -= step; }
        if (diff >= step >> 1) { code |= 2; diff -= step >> 1; }
        if (diff >= step >> 2) code |= 1;
        ima_apply(&st->pred, &st->index, code);
        out[4 + i / 2] |= (uint8_t)(i & 1 ? code << 4 : code);
    }
}

void rf_adpcm_decode(const uint8_t in[RF_ADPCM_BYTES], int16_t *pcm)
{
    int pred = (int16_t)(in[0] | in[1] << 8), index = clamp_index(in[2]);
    for (int i = 0; i < RF_SAMPLES; i++) {
        int code = i & 1 ? in[4 + i / 2] >> 4 : in[4 + i / 2] & 15;
        ima_apply(&pred, &index, code);
        pcm[i] = (int16_t)pred;
    }
}

/* ---------- USRP ---------- */

static void be32(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v; }
static uint32_t rbe32(const uint8_t *b) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }

size_t rf_usrp_build(uint8_t *out, uint32_t seq, int keyup, int type, const uint8_t *payload, size_t n)
{
    memcpy(out, "USRP", 4);
    be32(out + 4, seq);
    be32(out + 8, 0);
    be32(out + 12, keyup ? 1 : 0);
    be32(out + 16, 0);
    be32(out + 20, (uint32_t)type);
    be32(out + 24, 0);
    be32(out + 28, 0);
    if (n) memcpy(out + RF_USRP_HEADER, payload, n);
    return RF_USRP_HEADER + n;
}

int rf_usrp_parse(const uint8_t *b, size_t n, uint32_t *seq, int *keyup, int *type, const uint8_t **payload, size_t *pn)
{
    if (n < RF_USRP_HEADER || memcmp(b, "USRP", 4)) return -1;
    *seq = rbe32(b + 4);
    *keyup = rbe32(b + 12) != 0;
    *type = (int)rbe32(b + 20);
    *payload = b + RF_USRP_HEADER;
    *pn = n - RF_USRP_HEADER;
    return 0;
}

/* ---------- the debug link ---------- */

uint16_t rf_crc16(const uint8_t *b, size_t n)
{
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)(*b++ << 8);
        for (int k = 0; k < 8; k++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

size_t rf_dl_build(uint8_t *out, uint8_t cmd, uint8_t seq, const uint8_t *payload, size_t n)
{
    out[0] = 0xA5; out[1] = 0x5A; out[2] = cmd; out[3] = seq;
    out[4] = (uint8_t)(n & 0xFF); out[5] = (uint8_t)(n >> 8);
    if (n) memcpy(out + 6, payload, n);
    uint16_t c = rf_crc16(out + 2, n + 4);
    out[6 + n] = (uint8_t)(c & 0xFF);
    out[7 + n] = (uint8_t)(c >> 8);
    return n + 8;
}

int rf_dl_parse(const uint8_t *b, size_t n, uint8_t *cmd, uint8_t *seq, const uint8_t **payload, size_t *pn)
{
    if (n < 8 || b[0] != 0xA5 || b[1] != 0x5A) return 0;
    size_t len = (size_t)(b[4] | b[5] << 8);
    if (n != len + 8) return 0;
    if (rf_crc16(b + 2, len + 4) != (uint16_t)(b[6 + len] | b[7 + len] << 8)) return 0;
    *cmd = b[2]; *seq = b[3]; *payload = b + 6; *pn = len;
    return 1;
}

int rf_dl_take(struct rf_dl_rx *r, uint8_t c, uint8_t *cmd, uint8_t *seq, const uint8_t **payload, size_t *pn)
{
    if (r->n == 0 && c != 0xA5) return 0;
    if (r->n == 1 && c != 0x5A) { r->n = c == 0xA5 ? 1 : 0; return 0; }
    if (r->n >= sizeof r->b) { r->n = 0; return 0; }
    r->b[r->n++] = c;
    if (r->n < 6) return 0;
    size_t len = (size_t)(r->b[4] | r->b[5] << 8);
    if (len > RF_DL_REPLY_MAX + 8) { r->n = 0; return 0; }
    if (r->n < len + 8) return 0;
    int ok = rf_dl_parse(r->b, r->n, cmd, seq, payload, pn);
    r->n = 0;
    return ok;
}

int rf_kv(const char *text, size_t n, const char *key, char *out, size_t on)
{
    size_t kl = strlen(key);
    for (size_t i = 0; i < n;) {
        size_t e = i;
        while (e < n && text[e] != '\n') e++;
        if (e - i > kl && !memcmp(text + i, key, kl) && text[i + kl] == '=') {
            size_t vl = e - i - kl - 1;
            if (vl >= on) vl = on - 1;
            memcpy(out, text + i + kl + 1, vl);
            out[vl] = 0;
            return 1;
        }
        i = e + 1;
    }
    return 0;
}

static long long kv_int(const char *t, size_t n, const char *key, long long def)
{
    char v[32];
    return rf_kv(t, n, key, v, sizeof v) ? strtoll(v, NULL, 0) : def;
}
static void kv_str(const char *t, size_t n, const char *key, char *out, size_t on)
{
    if (!rf_kv(t, n, key, out, on)) out[0] = 0;
}

void rf_mhz(long long hz, char *out, size_t n)
{
    snprintf(out, n, "%lld.%04lld", hz / 1000000, (hz % 1000000) / 100);
}

/* ---------- the radio ---------- */

const char *rf_state_name(enum rf_state st)
{
    static const char *n[] = {"closed", "probing", "ppp", "up", "failed"};
    return st <= RF_FAILED ? n[st] : "?";
}

static void ppp_write(void *ctx, const uint8_t *b, size_t n)
{
    struct rf *r = ctx;
    if (r->fd < 0) return;
    while (n) {
        ssize_t w = write(r->fd, b, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) { usleep(2000); continue; }   /* the tty's buffer is full: it drains at 11.5 KB/s */
            return;
        }
        b += w;
        n -= (size_t)w;
    }
}

static void fail(struct rf *r, const char *why)
{
    snprintf(r->why, sizeof r->why, "%s", why);
    int was = r->state;
    r->state = RF_FAILED;
    r->qn = 0;
    r->waiting = 0;
    if (r->cos && r->on_cos) r->on_cos(r->ctx, 0);
    r->cos = r->keyed = 0;
    if (was != RF_FAILED && r->on_link) r->on_link(r->ctx, RF_FAILED, why);
}

static int queue(struct rf *r, uint8_t cmd, const uint8_t *payload, size_t n, int section)
{
    if (r->state != RF_UP || r->qn >= RF_QUEUE || n > RF_DL_REQ_MAX) return -1;
    r->q[r->qn].cmd = cmd;
    r->q[r->qn].n = (uint8_t)n;
    if (n) memcpy(r->q[r->qn].payload, payload, n);
    r->q[r->qn].section = section;
    r->qn++;
    return 0;
}

static void poll_view(struct rf *r, int section)
{
    uint8_t s = (uint8_t)section;
    for (int i = 0; i < r->qn; i++) if (r->q[i].cmd == RF_CMD_GET_VIEW && r->q[i].section == section) return;
    queue(r, RF_CMD_GET_VIEW, &s, 1, section);
}

int rf_radio(struct rf *r, int op, const uint8_t *args, size_t n)
{
    uint8_t b[RF_DL_REQ_MAX];
    if (n + 1 > sizeof b) return -1;
    b[0] = (uint8_t)op;
    if (n) memcpy(b + 1, args, n);
    return queue(r, RF_CMD_RADIO, b, n + 1, -1);
}
int rf_radio8(struct rf *r, int op, int v) { uint8_t a = (uint8_t)v; return rf_radio(r, op, &a, 1); }
int rf_radio16(struct rf *r, int op, unsigned v) { uint8_t a[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; return rf_radio(r, op, a, 2); }
int rf_radio32(struct rf *r, int op, uint32_t v)
{
    uint8_t a[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    return rf_radio(r, op, a, 4);
}

/* a section of the view: what a control head shows of it */
static void take_view(struct rf *r, int section, const char *t, size_t n)
{
    struct rf_view *v = &r->view;
    if (section == 0) {
        kv_str(t, n, "state", v->state, sizeof v->state);
        kv_str(t, n, "mode", v->mode, sizeof v->mode);
        kv_str(t, n, "tx_deny", v->tx_deny, sizeof v->tx_deny);
        v->can_tx = (int)kv_int(t, n, "can_tx", 1);
        v->vfo = (int)kv_int(t, n, "vfo", 0);
        v->zone_index = (int)kv_int(t, n, "zone_index", 0);
        v->zone_pos = (int)kv_int(t, n, "zone_pos", 0);
        v->zone_size = (int)kv_int(t, n, "zone_size", 0);
        v->zone_count = (int)kv_int(t, n, "zone_count", 0);
        v->channel_number = (int)kv_int(t, n, "channel_number", 0);
        kv_str(t, n, "zone_name", v->zone_name, sizeof v->zone_name);
        kv_str(t, n, "channel_name", v->channel_name, sizeof v->channel_name);
        kv_str(t, n, "power_name", v->power_name, sizeof v->power_name);
        v->rx_hz = kv_int(t, n, "rx_hz", 0);
        v->tx_hz = kv_int(t, n, "tx_hz", 0);
        v->squelch = (int)kv_int(t, n, "squelch", 0);
        v->monitor = (int)kv_int(t, n, "monitor", 0);
        v->rssi_dbm = (int)kv_int(t, n, "rssi_dbm", -140);
        v->have = 1;
        /* another channel (or zone, or the VFO): its talk target is read again before it is shown */
        long long key = v->rx_hz * 31 + v->channel_number * 7 + v->zone_index * 3 + v->zone_pos + v->vfo * 1000003LL + (v->mode[0] << 8);
        if (key != v->chan_key) {
            v->chan_key = key;
            v->target_fresh = 0;
            if (!strcmp(v->mode, "dmr")) poll_view(r, 2);
        }
    } else if (section == 2) {
        v->target_id = (unsigned)kv_int(t, n, "dmr.target_id", 0);
        v->target_private = (int)kv_int(t, n, "dmr.target_private", 0);
        v->modem_voice = (int)kv_int(t, n, "dmr.modem_voice", 0);
        kv_str(t, n, "dmr.target_name", v->target_name, sizeof v->target_name);
        v->target_fresh = 1;
    } else if (section == 3) {
        v->call_src = (unsigned)kv_int(t, n, "call.src", 0);
        v->call_dst = (unsigned)kv_int(t, n, "call.dst", 0);
        v->call_group = (int)kv_int(t, n, "call.group", 1);
        v->call_to_us = (int)kv_int(t, n, "call.to_us", 0);
        kv_str(t, n, "call.src_name", v->call_src_name, sizeof v->call_src_name);
        kv_str(t, n, "call.dst_name", v->call_dst_name, sizeof v->call_dst_name);
        v->call_have = v->call_src != 0;
    } else if (section == 7) {
        v->battery_pct = (int)kv_int(t, n, "battery_pct", -1);
    } else if (section == RF_VIEW_USRP) {
        v->usrp_built = (int)kv_int(t, n, "usrp.built", 1);
        v->usrp_keyed = (int)kv_int(t, n, "usrp.keyed", 0);
        v->usrp_tx = (int)kv_int(t, n, "usrp.tx", 0);
        v->usrp_refused = (long)kv_int(t, n, "usrp.refused", 0);
        v->usrp_have = 1;
        /* our frames reached it (keyed) but it isn't transmitting for us: audio it can't take in that mode, FM on a
         * board without the transmit tap, DMR on one whose modem keeps the voice (usb-audio.md 9.1) */
        if (r->keyed && v->usrp_keyed && !v->usrp_tx) {
            r->tx_refused = 1;
            if (!strcmp(r->tx_mode, "fm")) r->fm_refused = 1;
            else r->dmr_refused = 1;
        }
        /* no USRP in its firmware: nothing we send is taken, in any mode */
        if (r->keyed && !v->usrp_built) r->tx_refused = 1;
    }
    if (r->on_view) r->on_view(r->ctx);
}

static void on_dl_reply(struct rf *r, uint8_t cmd, uint8_t seq, const uint8_t *p, size_t n)
{
    if (!r->waiting || seq != r->wait_seq || (cmd & 0x7F) != r->wait_cmd || !(cmd & 0x80)) return;
    r->waiting = 0;
    int status = n ? p[0] : 2;
    if (r->wait_cmd == RF_CMD_GET_VIEW && status == 0 && n >= 6) take_view(r, r->wait_section, (const char *)p + 6, n - 6);
    if (r->wait_cmd == RF_CMD_RADIO) { poll_view(r, 0); if (!strcmp(r->view.mode, "dmr")) poll_view(r, 2); }   /* to see what it did */
}

static void on_udp(void *ctx, uint32_t src, uint16_t sport, uint16_t dport, const uint8_t *d, size_t n)
{
    struct rf *r = ctx;
    if (getenv("RF_DEBUG")) {
        fprintf(stderr, "rf: udp from %08x:%u to port %u, %zu bytes:", src, sport, dport, n);
        for (size_t i = 0; i < n && i < 24; i++) fprintf(stderr, " %02x", d[i]);
        if (n > 8) fprintf(stderr, " ... %02x %02x", d[n - 2], d[n - 1]);
        fprintf(stderr, "\n");
    }
    if (src != r->ppp.peer_ip) return;
    if (dport == RF_DL_LOCAL_PORT) {
        /* the radio's debug link over UDP is the serial port's byte stream (usb-network.md 1): a reply longer than
         * 512 bytes comes in more than one datagram, so they are put together as the cable's bytes are */
        for (size_t i = 0; i < n; i++) {
            uint8_t cmd, seq;
            const uint8_t *p;
            size_t pn;
            if (rf_dl_take(&r->udprx, d[i], &cmd, &seq, &p, &pn)) on_dl_reply(r, cmd, seq, p, pn);
        }
        return;
    }
    if (dport != RF_USRP_PEER_PORT) return;
    uint32_t useq;
    int keyup, type;
    const uint8_t *p;
    size_t pn;
    if (rf_usrp_parse(d, n, &useq, &keyup, &type, &p, &pn) < 0) { r->bad++; return; }
    r->usrp_type = type;
    if (keyup && !r->cos) { r->cos = 1; if (r->on_cos) r->on_cos(r->ctx, 1); poll_view(r, 3); }
    if (keyup) r->rx_at = r->now;
    if (keyup && pn) {
        int16_t pcm[RF_SAMPLES];
        int ok = 1;
        if (type == RF_USRP_ADPCM && pn == RF_ADPCM_BYTES) rf_adpcm_decode(p, pcm);
        else if (type == RF_USRP_VOICE && pn == RF_SAMPLES * 2) for (int i = 0; i < RF_SAMPLES; i++) pcm[i] = (int16_t)(p[2 * i] | p[2 * i + 1] << 8);
        else { ok = 0; r->bad++; }
        if (ok) { r->rx_frames++; if (r->on_pcm) r->on_pcm(r->ctx, pcm, RF_SAMPLES); }
    }
    if (!keyup && r->cos) { r->cos = 0; if (r->on_cos) r->on_cos(r->ctx, 0); poll_view(r, 0); }
}

static void on_ppp_state(void *ctx, int up, const char *why)
{
    struct rf *r = ctx;
    if (up && (!r->ppp.peer_ip || !r->ppp.my_ip)) {
        /* IPCP opened without addresses: the radio has none to give, as one with no DMR ID does (ppp.md 3) */
        ppp_close(&r->ppp);
        fail(r, "the radio has no DMR ID: set one in its codeplug");
        return;
    }
    if (up) {
        char a[20];
        r->state = RF_UP;
        r->dmr_id = r->ppp.peer_ip & 0xFFFFFF;
        ppp_ip_str(r->ppp.peer_ip, a, sizeof a);
        snprintf(r->why, sizeof r->why, "%s", a);
        /* a header-only frame: the radio sends what it hears to us from now on */
        uint8_t u[RF_USRP_HEADER];
        rf_usrp_build(u, r->tx_seq++, 0, RF_USRP_ADPCM, NULL, 0);
        ppp_send_udp(&r->ppp, r->ppp.peer_ip, RF_USRP_PEER_PORT, RF_USRP_RADIO_PORT, u, sizeof u);
        r->poll_at = 0;
        poll_view(r, 0);
        poll_view(r, 2);
        poll_view(r, 7);
        poll_view(r, RF_VIEW_USRP);   /* whether its firmware has USRP: audio both ways, or the radio's own */
        if (r->on_link) r->on_link(r->ctx, RF_UP, a);
    } else if (r->state == RF_UP || r->state == RF_PPP) {
        fail(r, why);
    }
}

void rf_init(struct rf *r)
{
    rf_link_fn l = r->on_link;
    rf_view_fn v = r->on_view;
    rf_pcm_fn p = r->on_pcm;
    rf_cos_fn c = r->on_cos;
    void *ctx = r->ctx;
    memset(r, 0, sizeof *r);
    r->on_link = l; r->on_view = v; r->on_pcm = p; r->on_cos = c; r->ctx = ctx;
    r->fd = -1;
    r->view.battery_pct = -1;
}

static void send_version(struct rf *r)
{
    uint8_t f[16];
    size_t n = rf_dl_build(f, RF_CMD_VERSION, ++r->seq, NULL, 0);
    ppp_write(r, f, n);
    r->deadline = r->now + 800;
}

void rf_start(struct rf *r, int fd, long long now_ms)
{
    rf_init(r);
    r->fd = fd;
    r->now = now_ms;
    r->tx_seq = (uint32_t)(now_ms / 20);   /* a frame's count by the clock: never backwards for the radio, link after link */
    struct termios t;
    if (tcgetattr(fd, &t) == 0) {
        cfmakeraw(&t);
        cfsetispeed(&t, B115200);
        cfsetospeed(&t, B115200);
        t.c_cflag |= CLOCAL | CREAD;
        t.c_cflag &= ~(tcflag_t)CRTSCTS;
        t.c_cc[VMIN] = 0;
        t.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &t);
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    tcflush(fd, TCIOFLUSH);
    r->state = RF_PROBING;
    r->probes = 1;
    send_version(r);
    if (r->on_link) r->on_link(r->ctx, RF_PROBING, "asking the radio what it is");
}

/* VERSION's answer: a RadioFoundry radio; then PPP */
static void on_version(struct rf *r, const uint8_t *p, size_t n)
{
    if (n < 1 || p[0] != 0) { fail(r, "the radio refused VERSION"); return; }
    const char *t = (const char *)p + 1;
    char release[32], git[16];
    kv_str(t, n - 1, "board", r->board, sizeof r->board);
    kv_str(t, n - 1, "release", release, sizeof release);
    kv_str(t, n - 1, "git", git, sizeof git);
    snprintf(r->version, sizeof r->version, "%s", release[0] ? release : git);
    ppp_init(&r->ppp, 0, (uint32_t)(r->now * 2654435761u) | 1);
    r->ppp.write = ppp_write;
    r->ppp.on_udp = on_udp;
    r->ppp.on_state = on_ppp_state;
    r->ppp.ctx = r;
    r->state = RF_PPP;
    r->deadline = r->now + 40000;
    ppp_open(&r->ppp, r->now);
    if (r->on_link) r->on_link(r->ctx, RF_PPP, r->board);
}

int rf_read(struct rf *r, long long now_ms)
{
    uint8_t b[1024];
    r->now = now_ms;
    if (r->fd < 0 || r->state == RF_CLOSED) return 0;
    for (int k = 0; k < 16; k++) {
        ssize_t n = read(r->fd, b, sizeof b);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) return 0;
            fail(r, "the cable has gone");
            return -1;
        }
        if (n == 0) return 0;
        if (r->state == RF_PROBING) {
            for (ssize_t i = 0; i < n; i++) {
                uint8_t cmd, seq;
                const uint8_t *p;
                size_t pn;
                if (rf_dl_take(&r->dlrx, b[i], &cmd, &seq, &p, &pn) && cmd == (RF_CMD_VERSION | 0x80) && seq == r->seq) {
                    on_version(r, p, pn);
                    if (i + 1 < n && r->state == RF_PPP) ppp_input(&r->ppp, b + i + 1, (size_t)(n - i - 1), now_ms);
                    break;
                }
            }
        } else if (r->state == RF_PPP || r->state == RF_UP) {
            ppp_input(&r->ppp, b, (size_t)n, now_ms);
        }
    }
    return 0;
}

static void send_request(struct rf *r, uint8_t cmd, const uint8_t *payload, size_t pn, int section, long long now_ms)
{
    uint8_t f[RF_DL_REQ_MAX + 8];
    size_t n = rf_dl_build(f, cmd, ++r->seq, payload, pn);
    r->wait_cmd = cmd;
    r->wait_seq = r->seq;
    r->wait_section = section;
    r->waiting = 1;
    r->wait_at = now_ms;
    ppp_send_udp(&r->ppp, r->ppp.peer_ip, RF_DL_LOCAL_PORT, RF_DL_PORT, f, n);
}

void rf_tick(struct rf *r, long long now_ms)
{
    r->now = now_ms;
    switch (r->state) {
    case RF_PROBING:
        if (now_ms > r->deadline) {
            if (r->probes++ < 4) send_version(r);
            else fail(r, "no answer: not a RadioFoundry radio, or its debug link is off");
        }
        return;
    case RF_PPP:
        ppp_tick(&r->ppp, now_ms);
        if (r->state == RF_PPP && now_ms > r->deadline) fail(r, "PPP did not come up");
        return;
    case RF_UP:
        break;
    default:
        return;
    }
    ppp_tick(&r->ppp, now_ms);
    if (r->state != RF_UP) return;
    /* the end of what it heard, if its keyup 0 was lost */
    if (r->cos && now_ms - r->rx_at > 500) { r->cos = 0; if (r->on_cos) r->on_cos(r->ctx, 0); }
    /* a request: one at a time, never while we transmit (the radio answers nothing then) */
    if (r->waiting && now_ms - r->wait_at > 1500) { r->waiting = 0; r->udprx.n = 0; }
    if (!r->waiting && r->qn > 0 && !r->keyed) {
        send_request(r, r->q[0].cmd, r->q[0].payload, r->q[0].n, r->q[0].section, now_ms);
        memmove(&r->q[0], &r->q[1], sizeof r->q[0] * (size_t)(r->qn - 1));
        r->qn--;
    }
    /* but once during a transmission: a radio that refused the frames (FM without the transmit tap, DMR where the
     * modem keeps the voice) isn't transmitting and still answers; one that took them answers nothing, and the
     * request just lapses */
    if (r->keyed && !r->tx_probed && !r->waiting && now_ms - r->keyed_at >= 400) {
        uint8_t s = RF_VIEW_USRP;
        r->tx_probed = 1;
        send_request(r, RF_CMD_GET_VIEW, &s, 1, RF_VIEW_USRP, now_ms);
    }
    /* the view, now and then: less while the cable carries speech */
    if (!r->keyed && r->qn == 0 && now_ms >= r->poll_at) {
        r->poll_n++;
        if (r->cos) {
            r->poll_at = now_ms + 3000;
            poll_view(r, !strcmp(r->view.mode, "dmr") && (r->poll_n & 1) ? 3 : 0);
        } else {
            r->poll_at = now_ms + 1000;
            poll_view(r, 0);
            if (!strcmp(r->view.mode, "dmr") && r->poll_n % 4 == 0) poll_view(r, 2);
            if (r->poll_n % 15 == 0) poll_view(r, 7);
        }
    }
}

int rf_send(struct rf *r, const int16_t *pcm)
{
    uint8_t u[RF_USRP_HEADER + RF_ADPCM_BYTES];
    size_t n;
    if (r->state != RF_UP) return -1;
    if (pcm) {
        uint8_t a[RF_ADPCM_BYTES];
        if (!r->keyed) {   /* from rest, each transmission */
            r->keyed = 1; r->enc.pred = r->enc.index = 0; r->keyed_at = r->now;
            r->tx_probed = r->tx_refused = 0;
            snprintf(r->tx_mode, sizeof r->tx_mode, "%s", r->view.mode);
        }
        rf_adpcm_encode(&r->enc, pcm, a);
        n = rf_usrp_build(u, r->tx_seq++, 1, RF_USRP_ADPCM, a, sizeof a);
        r->tx_frames++;
    } else {
        n = rf_usrp_build(u, r->tx_seq++, 0, RF_USRP_ADPCM, NULL, 0);
        r->keyed = 0;
        r->poll_at = r->now + 300;
    }
    return ppp_send_udp(&r->ppp, r->ppp.peer_ip, RF_USRP_PEER_PORT, RF_USRP_RADIO_PORT, u, n);
}

void rf_stop(struct rf *r)
{
    enum rf_state was = r->state;
    if (was == RF_UP && r->keyed) rf_send(r, NULL);
    r->state = RF_CLOSED;              /* first, so the hang-up is not a failure */
    if (was == RF_PPP || was == RF_UP) ppp_close(&r->ppp);
    r->fd = -1;
}
