// SPDX-License-Identifier: AGPL-3.0-or-later
/* rfradio: a stand-in RadioFoundry DM-32UV for testing the RadioHead app, on a
 * pseudo-terminal as its programming cable. It answers as RadioFoundry's
 * specifications say the radio does (debuglink.md, ppp.md, usb-audio.md 9.1,
 * usrp-adpcm.md 5), from the radio's side of the same code (rfppp.c,
 * rfoundry.c):
 *
 *   - the debug link on the cable: VERSION, as a DM-32UV with PPP and USRP;
 *   - a frame starting 0x7E: PPP, passively, the radio 12.<ID> and the host
 *     13.<ID>; LCP Terminate gives the cable back to the debug link;
 *   - over PPP, the debug link on UDP 3334: VERSION, GET_VIEW (sections 0
 *     core, 2 dmr, 3 dmr_call, 7 features, 18 usrp, the whole section each
 *     time, as a default build answers) and RADIO (channel step, zone position, zone,
 *     VFO frequency, power, squelch, monitor, DMR talk target, volume);
 *     nothing at all while the host transmits, as the radio does;
 *   - USRP on UDP 34001: ADPCM frames with keyup key it: on a DMR channel a
 *     transmission it checks (frames, level, the tone's frequency). On FM it
 *     refuses them and counts them in usrp.refused, as a DM-32UV without an FM
 *     transmit tap does, still answering; with -f (or "fm accept") it takes
 *     them as on DMR, as one with the tap does. 300 ms without keyup unkeys
 *     it. What it "hears" goes to the host on 32001.
 *
 * Two zones of channels, DMR and FM. Commands, on 127.0.0.1 CTLPORT:
 *   call SRC TG SECONDS [NAME]   a DMR group call heard: a 1 kHz tone as ADPCM, keyup, then keyup 0
 *   stats                        the link, the last transmission checked, what was refused
 *   kick                         LCP Terminate: the radio hangs up
 *   fm accept|refuse             FM transmit audio taken, or refused (the default without -f)
 *   usrp off|on                  a firmware built without USRP (usrp.built=0, nothing sent or taken on 34001), or with
 *   modem on|unsaid|off          a radio whose DMR modem keeps the voice (dmr.modem_voice=1, RadioFoundry 2062):
 *                                FM both ways on USRP, DMR frames from the host refused; unsaid: the same without
 *                                dmr.modem_voice in its view, so the host learns it from the refusal; off: a DM-32UV
 *   mute on|off                  stop answering anything, as if unplugged
 *
 *   rfradio DIR [-c CTLPORT] [-i DMRID] [-f]     DIR/pty names the terminal, DIR/ready says it is there
 *   rfradio ctl [-c CTLPORT] COMMAND...
 * Every line it prints starts with "rfradio:". */
#include <arpa/inet.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pty.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "../rfoundry.h"
#include "../rfppp.h"

static int pty = -1, ctl = -1, muted, fm_tx, no_usrp, modem_voice, modem_said;
static struct ppp P;
static int in_ppp;
static struct rf_dl_rx dlrx;
static unsigned dmr_id = 1234567;
static uint32_t radio_ip, host_ip;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void say(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    printf("rfradio: ");
    vprintf(fmt, a);
    printf("\n");
    fflush(stdout);
    va_end(a);
}

/* ---------- the radio's state ---------- */

struct chan { const char *name; long long rx, tx; const char *mode; unsigned tg; };
static const struct chan zone1[] = {
    {"DMR Local", 438800000, 438800000, "dmr", 9}, {"DMR UK Wide", 439412500, 430412500, "dmr", 2350},
    {"FM Simplex", 145500000, 145500000, "fm", 0}, {"FM Repeater", 145650000, 145050000, "fm", 0}};
static const struct chan zone2[] = {{"Hotspot", 434000000, 434000000, "dmr", 9990}, {"PMR 1", 446006250, 446006250, "fm", 0}};
static const struct { const char *name; const struct chan *ch; int n; } zones[] = {{"Zone 1", zone1, 4}, {"Second zone", zone2, 2}};
static const char *powers[] = {"Low", "Mid", "High"};

static struct {
    int zone, pos, vfo, power, squelch, monitor, volume;
    long long vfo_hz;
    unsigned target; int target_private, target_set;
    /* a call heard */
    int rx, rx_frames_left; unsigned call_src, call_dst; char call_name[32];
    struct rf_adpcm enc; long long rx_next; uint32_t rx_seq; unsigned rx_phase;
    /* what the host sends */
    int keyed; long long keyed_at, last_key; unsigned tx_frames, tx_calls, refused, ignored_while_tx, bad;
    long long host_keyup_at;           /* the last frame with keyup, taken or refused: usrp.keyed */
    int fm_refusing;                   /* this keyup was refused (counted once, as the radio counts a keyup) */
    double tx_energy; long tx_crossings; int tx_last_sign; long tx_samples; char last_tx[200];
    unsigned ops;
} R = {.power = 1, .squelch = 3, .volume = 8};

static const struct chan *cur(void) { return &zones[R.zone].ch[R.pos]; }
static const char *cur_mode(void) { return cur()->mode; }

static void view_text(int section, char *t, size_t n)
{
    const struct chan *c = cur();
    long long rx = R.vfo ? R.vfo_hz : c->rx, tx = R.vfo ? R.vfo_hz : c->tx;
    if (section == 0)
        snprintf(t, n, "section=core\nview=7\nstate=%s\ntx_deny=%s\ndata_deny=none\npacket_deny=none\ncan_tx=1\nmode=%s\nvfo=%d\nvfo_index=0\n"
                       "zone_index=%d\nzone_pos=%d\nzone_size=%d\nzone_count=2\nzone_name=%s\nchannel_number=%d\nchannel_name=%s\n"
                       "rx_hz=%lld\ntx_hz=%lld\npower=%d\npower_name=%s\npower_count=3\nsquelch=%d\nmonitor=%d\ntone_ok=1\n"
                       "rssi_dbm=%d\nnoise=12\nserial=%u\n",
                 R.keyed ? "tx" : R.rx ? "rx" : "idle", !strcmp(c->mode, "fm") ? "none" : "none", c->mode, R.vfo,
                 R.zone, R.pos, zones[R.zone].n, zones[R.zone].name, R.zone * 10 + R.pos + 1, R.vfo ? "VFO" : c->name,
                 rx, tx, R.power, powers[R.power], R.squelch, R.monitor, R.rx ? -78 : -121, R.ops);
    else if (section == 2)
        snprintf(t, n, "section=dmr\ndmr.built=1\ndmr.modem_voice=%d\ndmr.target_id=%u\ndmr.target_private=%d\ndmr.target_name=%s\n"
                       "dmr.cc=1\ndmr.ts=2\n",
                 modem_voice && modem_said, R.target_set ? R.target : c->tg, R.target_private, (R.target_set ? R.target : c->tg) == 2350 ? "UK Wide" : "");
    else if (section == 3)
        snprintf(t, n, "section=dmr_call\ncall.src=%u\ncall.dst=%u\ncall.group=1\ncall.to_us=0\ncall.src_name=%s\ncall.dst_name=%s\n",
                 R.rx ? R.call_src : 0, R.rx ? R.call_dst : 0, R.rx ? R.call_name : "", R.rx && R.call_dst == 2350 ? "UK Wide" : "");
    else if (section == 7)
        snprintf(t, n, "section=features\nbattery=ok\nbattery_pct=87\nbattery_mv=7900\nvolume.step=%d\n", R.volume);
    else if (section == 18 && no_usrp)
        snprintf(t, n, "section=usrp\nusrp.built=0\n");
    else if (section == 18)
        snprintf(t, n, "section=usrp\nusrp.peer=%u.%u.%u.%u\nusrp.keyed=%d\nusrp.tx=%d\nusrp.cos=%d\nusrp.rx_on=1\nusrp.refused=%u\n",
                 host_ip >> 24, (host_ip >> 16) & 255, (host_ip >> 8) & 255, host_ip & 255,
                 R.host_keyup_at && now_ms() - R.host_keyup_at <= 300, R.keyed, R.rx, R.refused);
    else
        snprintf(t, n, "section=other\n");
}

static void version_text(char *t, size_t n)
{
    snprintf(t, n, "proto=1\nview=7\ngit=0f0f0f0f\nrelease=test\nsource=local\nboard=DM-32UV\n"
                   "features=FM,SUBTONE,DMR,HOSTLINK,DEBUGLINK,NET_PPP,DMR_IP_GATEWAY,NET_USRP\nreq_max=64\nreply_max=1024\n");
}

/* a debug link request: the reply, or 0 for none */
static size_t debug_request(uint8_t cmd, uint8_t seq, const uint8_t *p, size_t n, uint8_t *out)
{
    uint8_t r[RF_DL_REPLY_MAX];
    size_t rn = 1;
    r[0] = 0;
    if (cmd == RF_CMD_VERSION) {
        version_text((char *)r + 1, sizeof r - 1);
        rn += strlen((char *)r + 1);
    } else if (cmd == RF_CMD_GET_VIEW && n >= 1) {
        uint32_t ms = (uint32_t)now_ms();
        memcpy(r + 1, &ms, 4);
        r[5] = (uint8_t)(p[0] + 1);
        view_text(p[0], (char *)r + 6, sizeof r - 6);
        rn = 6 + strlen((char *)r + 6);
    } else if (cmd == RF_CMD_RADIO && n >= 1) {
        int op = p[0];
        const uint8_t *a = p + 1;
        size_t an = n - 1;
        R.ops++;
        switch (op) {
        case RF_OP_CHANNEL_STEP:
            if (an < 1) { r[0] = 2; break; }
            R.vfo = 0;
            R.pos = (R.pos + (int8_t)a[0] + zones[R.zone].n) % zones[R.zone].n;
            R.target_set = 0;
            say("channel %d %s", R.pos + 1, cur()->name);
            break;
        case RF_OP_ZONE_POS:
            if (an < 2 || (a[0] | a[1] << 8) >= zones[R.zone].n) { r[0] = 2; break; }
            R.vfo = 0; R.pos = a[0] | a[1] << 8; R.target_set = 0;
            say("channel %d %s", R.pos + 1, cur()->name);
            break;
        case RF_OP_ZONE:
            if (an < 2 || (a[0] | a[1] << 8) >= 2) { r[0] = 2; break; }
            R.vfo = 0; R.zone = a[0] | a[1] << 8; R.pos = 0; R.target_set = 0;
            say("zone %s", zones[R.zone].name);
            break;
        case RF_OP_VFO_SET:
            if (an < 4) { r[0] = 2; break; }
            R.vfo = 1; R.vfo_hz = a[0] | a[1] << 8 | a[2] << 16 | (long long)a[3] << 24;
            say("vfo %lld", R.vfo_hz);
            break;
        case RF_OP_POWER: R.power = (R.power + (an ? (int8_t)a[0] : 1) + 3) % 3; say("power %s", powers[R.power]); break;
        case RF_OP_SQUELCH: R.squelch += an ? (int8_t)a[0] : 1; if (R.squelch < 0) R.squelch = 0; if (R.squelch > 9) R.squelch = 9; say("squelch %d", R.squelch); break;
        case RF_OP_MONITOR: R.monitor = an ? a[0] : 0; say("monitor %d", R.monitor); break;
        case RF_OP_DMR_TARGET:
            if (an < 4) { r[0] = 2; break; }
            if (strcmp(cur_mode(), "dmr")) { r[0] = 7; break; }
            R.target = (unsigned)(a[0] | a[1] << 8 | a[2] << 16);
            R.target_private = (a[3] & 1) != 0;
            R.target_set = 1;
            say("target %s%u", R.target_private ? "private " : "TG ", R.target);
            break;
        case RF_OP_DMR_TARGET_CLEAR: R.target_set = 0; say("target cleared"); break;
        case RF_OP_VOLUME: R.volume = an ? a[0] : 8; say("volume %d", R.volume); break;
        default: r[0] = 2;
        }
    } else r[0] = 1;
    return rf_dl_build(out, cmd | 0x80, seq, r, rn);
}

/* ---------- the cable ---------- */

static void write_pty(void *ctx, const uint8_t *b, size_t n)
{
    (void)ctx;
    if (muted) return;
    while (n) {
        ssize_t w = write(pty, b, n);
        if (w <= 0) { usleep(1000); continue; }
        b += w; n -= (size_t)w;
    }
}

static void usrp_send(int keyup, const uint8_t *payload, size_t n)
{
    uint8_t u[RF_USRP_HEADER + RF_ADPCM_BYTES];
    if (no_usrp) return;
    size_t un = rf_usrp_build(u, R.rx_seq++, keyup, RF_USRP_ADPCM, payload, n);
    ppp_send_udp(&P, host_ip, RF_USRP_RADIO_PORT, RF_USRP_PEER_PORT, u, un);
}

static void tx_end(const char *how)
{
    double rms = R.tx_samples ? sqrt(R.tx_energy / (double)R.tx_samples) : 0;
    double hz = R.tx_samples ? R.tx_crossings * 8000.0 / 2.0 / (double)R.tx_samples : 0;
    snprintf(R.last_tx, sizeof R.last_tx, "tx %s on %s to %s%u: %u frames, rms %.0f, about %.0f Hz, %s",
             cur()->name, cur_mode(), R.target_private ? "private " : "TG ", R.target_set ? R.target : cur()->tg,
             R.tx_frames, rms, hz, how);
    say("%s", R.last_tx);
    R.keyed = 0;
}

static void on_udp(void *ctx, uint32_t src, uint16_t sport, uint16_t dport, const uint8_t *d, size_t n)
{
    (void)ctx;
    if (src != host_ip) return;
    if (dport == RF_DL_PORT) {
        uint8_t cmd, seq, out[RF_DL_REPLY_MAX + 16];
        const uint8_t *p;
        size_t pn;
        if (R.keyed) { R.ignored_while_tx++; return; }   /* the radio answers nothing while the host transmits */
        if (!rf_dl_parse(d, n, &cmd, &seq, &p, &pn)) return;
        size_t on = debug_request(cmd, seq, p, pn, out);
        /* as the radio does: its serial byte stream over UDP, in datagrams of at most 512 bytes */
        for (size_t o = 0; o < on; o += 512) ppp_send_udp(&P, host_ip, RF_DL_PORT, sport, out + o, on - o > 512 ? 512 : on - o);
        return;
    }
    if (dport != RF_USRP_RADIO_PORT || no_usrp) return;   /* without USRP nothing listens there */
    uint32_t useq;
    int keyup, type;
    const uint8_t *p;
    size_t pn;
    if (rf_usrp_parse(d, n, &useq, &keyup, &type, &p, &pn) < 0) { R.bad++; return; }
    if (!keyup) {
        R.fm_refusing = 0;
        if (R.keyed) tx_end("unkeyed");
        return;
    }
    if (type != RF_USRP_ADPCM || pn != RF_ADPCM_BYTES) { R.bad++; return; }
    R.host_keyup_at = now_ms();
    if (!strcmp(cur_mode(), "fm") && !fm_tx) {
        if (!R.fm_refusing) { R.fm_refusing = 1; R.refused++; say("refused: FM transmit audio is not linked on this radio"); }
        return;
    }
    if (!strcmp(cur_mode(), "dmr") && modem_voice) {
        if (!R.fm_refusing) { R.fm_refusing = 1; R.refused++; say("refused: the DMR modem keeps the voice on this radio"); }
        return;
    }
    if (!R.keyed) {
        R.keyed = 1; R.keyed_at = now_ms(); R.tx_frames = 0; R.tx_calls++;
        R.tx_energy = 0; R.tx_crossings = 0; R.tx_samples = 0; R.tx_last_sign = 0;
        say("keyed by the host on %s", cur()->name);
    }
    R.last_key = now_ms();
    int16_t pcm[RF_SAMPLES];
    rf_adpcm_decode(p, pcm);
    R.tx_frames++;
    for (int i = 0; i < RF_SAMPLES; i++) {
        R.tx_energy += (double)pcm[i] * pcm[i];
        int s = pcm[i] > 200 ? 1 : pcm[i] < -200 ? -1 : 0;
        if (s && R.tx_last_sign && s != R.tx_last_sign) R.tx_crossings++;
        if (s) R.tx_last_sign = s;
    }
    R.tx_samples += RF_SAMPLES;
}

static void on_ppp(void *ctx, int up, const char *why)
{
    (void)ctx;
    say("ppp %s (%s)", up ? "up" : "down", why);
    if (!up) { if (R.keyed) tx_end("link down"); R.rx = 0; }
}

static void enter_ppp(void)
{
    ppp_init(&P, 1, 0x0D032000u);
    P.my_ip = radio_ip;
    P.peer_ip = host_ip;
    P.write = write_pty;
    P.on_udp = on_udp;
    P.on_state = on_ppp;
    in_ppp = 1;
    say("ppp: the cable is PPP now");
}

static void cable(const uint8_t *b, size_t n, long long now)
{
    for (size_t i = 0; i < n; i++) {
        if (!in_ppp) {
            uint8_t cmd, seq, out[RF_DL_REPLY_MAX + 16];
            const uint8_t *p;
            size_t pn;
            if (b[i] == 0x7E && dlrx.n == 0) {   /* PPP's flag where a request would start */
                enter_ppp();
                ppp_input(&P, b + i, n - i, now);
                return;
            }
            if (rf_dl_take(&dlrx, b[i], &cmd, &seq, &p, &pn)) {
                size_t on = debug_request(cmd, seq, p, pn, out);
                say("debug link on the cable: command 0x%02x", cmd);
                write_pty(NULL, out, on);
            }
        } else {
            ppp_input(&P, b + i, n - i, now);
            return;
        }
    }
}

/* ---------- commands ---------- */

static void command(char *line, char *reply, size_t n)
{
    char *argv[8];
    int argc = 0;
    for (char *t = strtok(line, " \n"); t && argc < 8; t = strtok(NULL, " \n")) argv[argc++] = t;
    if (!argc) { snprintf(reply, n, "error: nothing"); return; }
    if (!strcmp(argv[0], "call") && argc >= 4) {
        if (!ppp_up(&P)) { snprintf(reply, n, "error: no link"); return; }
        R.call_src = (unsigned)atoi(argv[1]);
        R.call_dst = (unsigned)atoi(argv[2]);
        R.rx_frames_left = atoi(argv[3]) * 50;
        snprintf(R.call_name, sizeof R.call_name, "%s", argc > 4 ? argv[4] : "");
        R.rx = 1;
        R.enc.pred = R.enc.index = 0;
        R.rx_next = now_ms();
        say("a call heard: %u to TG %u", R.call_src, R.call_dst);
        snprintf(reply, n, "ok");
    } else if (!strcmp(argv[0], "stats")) {
        snprintf(reply, n, "link %s; %u transmissions; last: %s; refused %u; ignored while transmitting %u; bad %u; ops %u",
                 ppp_up(&P) ? "up" : "down", R.tx_calls, R.last_tx[0] ? R.last_tx : "none", R.refused, R.ignored_while_tx, R.bad, R.ops);
    } else if (!strcmp(argv[0], "kick")) {
        if (in_ppp) { ppp_close(&P); in_ppp = 0; }
        snprintf(reply, n, "ok");
    } else if (!strcmp(argv[0], "fm") && argc > 1) {
        fm_tx = !strcmp(argv[1], "accept");
        snprintf(reply, n, "ok: FM transmit audio %s", fm_tx ? "taken" : "refused");
    } else if (!strcmp(argv[0], "usrp") && argc > 1) {
        no_usrp = !strcmp(argv[1], "off");
        snprintf(reply, n, "ok: USRP %s", no_usrp ? "not built" : "built");
    } else if (!strcmp(argv[0], "modem") && argc > 1) {
        modem_voice = strcmp(argv[1], "off") != 0;
        modem_said = !strcmp(argv[1], "on");
        fm_tx = modem_voice;
        snprintf(reply, n, "ok: the DMR voice %s", modem_voice ? "stays in the modem, FM linked" : "on USRP");
    } else if (!strcmp(argv[0], "mute") && argc > 1) {
        muted = !strcmp(argv[1], "on");
        snprintf(reply, n, "ok");
    } else snprintf(reply, n, "error: unknown command");
}

static int bind_udp(const char *addr, int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    inet_pton(AF_INET, addr, &a.sin_addr);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); exit(1); }
    return fd;
}

static int ctl_client(int port, int argc, char **argv)
{
    char b[512] = "", reply[1024];
    for (int i = 0; i < argc; i++) snprintf(b + strlen(b), sizeof b - strlen(b), "%s%s", i ? " " : "", argv[i]);
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sendto(fd, b, strlen(b), 0, (struct sockaddr *)&a, sizeof a);
    ssize_t r = recv(fd, reply, sizeof reply - 1, 0);
    if (r < 0) return 1;
    reply[r] = 0;
    printf("%s\n", reply);
    return strncmp(reply, "error", 5) == 0;
}

int main(int argc, char **argv)
{
    int ctlport = 17299, i = 1, client = 0;
    const char *dir = NULL;
    if (argc > 1 && !strcmp(argv[1], "ctl")) { client = 1; i = 2; }
    else if (argc > 1) dir = argv[i++];
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) ctlport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-i") && i + 1 < argc) dmr_id = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "-f")) fm_tx = 1;
        else { fprintf(stderr, "usage: rfradio DIR [-c CTLPORT] [-i DMRID] [-f] | rfradio ctl [-c CTLPORT] COMMAND\n"); return 2; }
    }
    if (client) return ctl_client(ctlport, argc - i, argv + i);
    if (!dir) { fprintf(stderr, "usage: rfradio DIR [-c CTLPORT] [-i DMRID] [-f]\n"); return 2; }
    radio_ip = 12u << 24 | (dmr_id & 0xFFFFFF);
    host_ip = 13u << 24 | (dmr_id & 0xFFFFFF);

    int slave;
    char name[128];
    if (openpty(&pty, &slave, name, NULL, NULL) < 0) { perror("openpty"); return 1; }
    struct termios t;
    tcgetattr(slave, &t);
    cfmakeraw(&t);
    tcsetattr(slave, TCSANOW, &t);
    char path[512];
    snprintf(path, sizeof path, "%s/pty", dir);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return 1; }
    fprintf(f, "%s", name);
    fclose(f);
    snprintf(path, sizeof path, "%s/ready", dir);
    f = fopen(path, "w");
    if (f) fclose(f);
    ctl = bind_udp("127.0.0.1", ctlport);
    fcntl(pty, F_SETFL, fcntl(pty, F_GETFL) | O_NONBLOCK);
    say("a DM-32UV, DMR ID %u, on %s, FM transmit audio %s; commands on 127.0.0.1:%d", dmr_id, name,
        fm_tx ? "taken" : "refused", ctlport);
    int slave_open = 1;
    for (;;) {
        struct pollfd p[2] = {{pty, POLLIN, 0}, {ctl, POLLIN, 0}};
        poll(p, 2, 5);
        long long now = now_ms();
        if (p[0].revents & POLLIN) {
            uint8_t b[2048];
            ssize_t r = read(pty, b, sizeof b);
            if (r > 0 && !muted) cable(b, (size_t)r, now);
        }
        /* keep the slave open until the app has it, so a hang-up reads as nothing rather than EIO */
        if (slave_open && (p[0].revents & POLLIN)) { close(slave); slave_open = 0; }
        if (p[1].revents & POLLIN) {
            char b[512], reply[1024];
            struct sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t r = recvfrom(ctl, b, sizeof b - 1, 0, (struct sockaddr *)&a, &al);
            if (r > 0) {
                b[r] = 0;
                command(b, reply, sizeof reply);
                sendto(ctl, reply, strlen(reply), 0, (struct sockaddr *)&a, al);
            }
        }
        if (in_ppp) {
            ppp_tick(&P, now);
            if (P.ended && !ppp_up(&P) && P.lcp.st == PL_CLOSED) { in_ppp = 0; say("ppp over: the cable is the debug link's again"); }
        }
        /* a call heard: a 1 kHz tone, a frame every 20 ms */
        if (R.rx && ppp_up(&P) && !R.keyed && now >= R.rx_next) {
            if (R.rx_frames_left-- > 0) {
                int16_t pcm[RF_SAMPLES];
                uint8_t a[RF_ADPCM_BYTES];
                for (int k = 0; k < RF_SAMPLES; k++, R.rx_phase++) pcm[k] = (int16_t)(9000 * sin(2 * M_PI * 1000 * R.rx_phase / 8000.0));
                rf_adpcm_encode(&R.enc, pcm, a);
                usrp_send(1, a, sizeof a);
                R.rx_next += 20;
            } else {
                usrp_send(0, NULL, 0);
                R.rx = 0;
                say("the call ended");
            }
        }
        if (R.keyed && now - R.last_key > 300) tx_end("timed out: no keyup for 300 ms");
        if (R.fm_refusing && now - R.host_keyup_at > 300) R.fm_refusing = 0;
    }
}
