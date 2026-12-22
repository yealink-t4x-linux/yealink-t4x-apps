// SPDX-License-Identifier: AGPL-3.0-or-later
/* A RadioFoundry radio's link (rfppp.c, rfoundry.c): the ADPCM frame
 * against usrp-adpcm.md 5's test vectors, the checksums against their check
 * values, two PPP ends against each other in memory (escapes, bytes one at a
 * time, echo, hang-up), then the link against the stand-in radio
 * (tools/rfradio) on a pseudo-terminal: what it is, its view, channel and
 * talk target requests, a call heard, a DMR transmission it checks, FM
 * refused by a radio without FM transmit audio and taken by one with it, a
 * hang-up from the radio and a new link.
 *   test_rfoundry RFRADIO */
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../rfoundry.h"
#include "../rfppp.h"

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* ---------- the pieces ---------- */

static void test_adpcm(void)
{
    int16_t s[320];
    for (int n = 0; n < 320; n++) s[n] = (int16_t)lround(8000 * sin(2 * M_PI * 1000 * n / 8000.0 + 0.3));
    CHECK(s[0] == 2364 && s[1] == 7076 && s[2] == 7643 && s[3] == 3732, "the vector's samples");
    struct rf_adpcm st = {0, 0};
    uint8_t f[RF_ADPCM_BYTES];
    rf_adpcm_encode(&st, s, f);
    static const uint8_t s1[4] = {0, 0, 0, 0}, c1[8] = {0x77, 0x77, 0xff, 0xcf, 0x77, 0xa0, 0xab, 0x28};
    CHECK(!memcmp(f, s1, 4) && !memcmp(f + 4, c1, 8), "frame 1's state and first codes");
    CHECK(st.pred == -3615 && st.index == 66, "after frame 1: %d %d", st.pred, st.index);
    rf_adpcm_encode(&st, s + 160, f);
    static const uint8_t s2[4] = {0xe1, 0xf1, 0x42, 0x00}, c2[8] = {0x35, 0xb0, 0xad, 0x28, 0x25, 0xa0, 0xbc, 0x38};
    CHECK(!memcmp(f, s2, 4) && !memcmp(f + 4, c2, 8), "frame 2's state and first codes");
    CHECK(st.pred == -3996 && st.index == 68, "after frame 2: %d %d", st.pred, st.index);
    /* frame 2 decodes on its own, close to what went in */
    int16_t out[160];
    rf_adpcm_decode(f, out);
    double sig = 0, err = 0;
    for (int i = 0; i < 160; i++) { sig += (double)s[160 + i] * s[160 + i]; err += (double)(s[160 + i] - out[i]) * (s[160 + i] - out[i]); }
    double snr = 10 * log10(sig / (err + 1));
    CHECK(snr > 15, "decoded frame 2: %.1f dB", snr);
    /* silence from rest is exact zeros */
    struct rf_adpcm z = {0, 0};
    int16_t zero[160] = {0};
    rf_adpcm_encode(&z, zero, f);
    rf_adpcm_decode(f, out);
    int nz = 0;
    for (int i = 0; i < 160; i++) nz += out[i] != 0;
    CHECK(nz == 0, "silence decodes to zeros (%d not)", nz);
    printf("ok adpcm: the vectors, %.1f dB\n", snr);
}

static void test_checksums(void)
{
    const uint8_t t[] = "123456789";
    CHECK(rf_crc16(t, 9) == 0x29B1, "CRC-16/CCITT-FALSE check value: %04x", rf_crc16(t, 9));
    CHECK((ppp_fcs16(0xFFFF, t, 9) ^ 0xFFFF) == 0x906E, "PPP FCS-16 check value");
    uint8_t f[64], cmd, seq;
    const uint8_t *p;
    size_t pn;
    size_t n = rf_dl_build(f, 0x09, 7, (const uint8_t *)"\x00", 1);
    CHECK(rf_dl_parse(f, n, &cmd, &seq, &p, &pn) && cmd == 9 && seq == 7 && pn == 1, "a debug link frame, built and parsed");
    f[n - 1] ^= 1;
    CHECK(!rf_dl_parse(f, n, &cmd, &seq, &p, &pn), "a bad CRC refused");
    uint8_t u[RF_USRP_HEADER + 4];
    uint32_t us;
    int k, ty;
    rf_usrp_build(u, 42, 1, 5, (const uint8_t *)"abcd", 4);
    CHECK(!memcmp(u, "USRP", 4) && u[7] == 42 && u[15] == 1 && u[23] == 5, "USRP header words big-endian");
    CHECK(rf_usrp_parse(u, sizeof u, &us, &k, &ty, &p, &pn) == 0 && us == 42 && k == 1 && ty == 5 && pn == 4, "USRP parsed");
    char v[32];
    const char *text = "section=core\nstate=rx\nchannel_name=DMR Local\nrx_hz=438800000\n";
    CHECK(rf_kv(text, strlen(text), "channel_name", v, sizeof v) && !strcmp(v, "DMR Local"), "a value");
    CHECK(!rf_kv(text, strlen(text), "channel", v, sizeof v), "a key's prefix is not the key");
    rf_mhz(438812500, v, sizeof v);
    CHECK(!strcmp(v, "438.8125"), "MHz: %s", v);
    printf("ok checksums, frames, values\n");
}

/* ---------- two PPP ends ---------- */

static struct ppp H, Rd;
static uint8_t wire[2][65536];
static size_t wn[2];
static int h_up, r_up;
static char got[2][256];
static void w_host(void *c, const uint8_t *b, size_t n) { (void)c; memcpy(wire[0] + wn[0], b, n); wn[0] += n; }
static void w_radio(void *c, const uint8_t *b, size_t n) { (void)c; memcpy(wire[1] + wn[1], b, n); wn[1] += n; }
static void st_host(void *c, int up, const char *w) { (void)c; (void)w; h_up = up; }
static void st_radio(void *c, int up, const char *w) { (void)c; (void)w; r_up = up; }
static void udp_host(void *c, uint32_t src, uint16_t sp, uint16_t dp, const uint8_t *d, size_t n) { (void)c; (void)src; (void)sp; (void)dp; memcpy(got[0], d, n); got[0][n] = 0; }
static void udp_radio(void *c, uint32_t src, uint16_t sp, uint16_t dp, const uint8_t *d, size_t n) { (void)c; (void)src; (void)sp; (void)dp; memcpy(got[1], d, n); got[1][n] = 0; }

/* what each wrote goes to the other: a byte at a time if slow */
static void pump(long long t, int slow)
{
    for (int k = 0; k < 20; k++) {
        size_t a = wn[0], b = wn[1];
        uint8_t ca[65536], cb[65536];
        memcpy(ca, wire[0], a); memcpy(cb, wire[1], b);
        wn[0] = wn[1] = 0;
        if (slow) { for (size_t i = 0; i < a; i++) ppp_input(&Rd, ca + i, 1, t); for (size_t i = 0; i < b; i++) ppp_input(&H, cb + i, 1, t); }
        else { ppp_input(&Rd, ca, a, t); ppp_input(&H, cb, b, t); }
        if (!a && !b) break;
    }
}

static void test_ppp(int slow)
{
    memset(&H, 0, sizeof H); memset(&Rd, 0, sizeof Rd);
    H.write = w_host; H.on_state = st_host; H.on_udp = udp_host;
    Rd.write = w_radio; Rd.on_state = st_radio; Rd.on_udp = udp_radio;
    Rd.my_ip = 0x0C123456; Rd.peer_ip = 0x0D123456;
    ppp_init(&H, 0, 0x11111111);
    ppp_init(&Rd, 1, 0x22222222);
    h_up = r_up = 0;
    wn[0] = wn[1] = 0;
    ppp_open(&H, 0);
    pump(0, slow);
    CHECK(h_up && r_up, "both ends up (%d %d)", h_up, r_up);
    CHECK(H.my_ip == 0x0D123456 && H.peer_ip == 0x0C123456, "the host took 13.x from the radio, the radio is 12.x");
    CHECK(H.tx_accm == 0 && H.rx_accm == 0, "ACCM 0 both ways");
    /* every awkward byte, both ways */
    char msg[64] = "flag \x7e esc \x7d xon \x11 xoff \x13 nul";
    msg[strlen(msg) + 1] = 0;
    ppp_send_udp(&H, H.peer_ip, 33340, 3334, msg, strlen(msg));
    ppp_send_udp(&Rd, Rd.peer_ip, 3334, 33340, "reply", 5);
    pump(1, slow);
    CHECK(!strcmp(got[1], msg) && !strcmp(got[0], "reply"), "UDP both ways");
    /* quiet for 16 s: an echo, answered, still up */
    ppp_tick(&H, 16000);
    pump(16000, slow);
    CHECK(ppp_up(&H) && ppp_up(&Rd), "an echo answered");
    /* the radio hangs up */
    ppp_close(&Rd);
    pump(17000, slow);
    CHECK(!h_up && H.ended, "the host saw the hang-up");
    printf("ok ppp%s: up, 13.x and 12.x, ACCM 0, UDP with every escape, echo, hang-up\n", slow ? " a byte at a time" : "");
}

/* ---------- the link against the stand-in radio ---------- */

static struct rf L;
static int heard, cos_on, cos_off, views;
static double heard_energy;
static long heard_cross; static int heard_sign; static long heard_samples;
static enum rf_state link_state;
static void on_link(void *c, enum rf_state st, const char *w) { (void)c; link_state = st; printf("   link: %s (%s)\n", rf_state_name(st), w ? w : ""); }
static void on_view(void *c) { (void)c; views++; }
static void on_cos(void *c, int on) { (void)c; if (on) cos_on++; else cos_off++; }
static void on_pcm(void *c, const int16_t *p, int n)
{
    (void)c;
    heard++;
    for (int i = 0; i < n; i++) {
        heard_energy += (double)p[i] * p[i];
        int s = p[i] > 200 ? 1 : p[i] < -200 ? -1 : 0;
        if (s && heard_sign && s != heard_sign) heard_cross++;
        if (s) heard_sign = s;
    }
    heard_samples += n;
}

static void run(int ms, int (*until)(void))
{
    long long end = now_ms() + ms;
    while (now_ms() < end && !(until && until())) {
        rf_read(&L, now_ms());
        rf_tick(&L, now_ms());
        usleep(2000);
    }
}
static int is_up(void) { return L.state == RF_UP && L.view.have; }
static int is_failed(void) { return L.state == RF_FAILED; }
static int call_over(void) { return cos_off > 0; }

static char rfradio[256], ctlport[16];
static int ctl(const char *cmd, char *out, size_t n)
{
    char line[512];
    snprintf(line, sizeof line, "%s ctl -c %s %s", rfradio, ctlport, cmd);
    FILE *p = popen(line, "r");
    if (!p) return -1;
    size_t r = fread(out, 1, n - 1, p);
    out[r] = 0;
    return pclose(p);
}

static int open_cable(const char *dir)
{
    char path[300], name[128] = "";
    snprintf(path, sizeof path, "%s/pty", dir);
    for (int i = 0; i < 100 && !name[0]; i++) {
        FILE *f = fopen(path, "r");
        if (f) { if (!fgets(name, sizeof name, f)) name[0] = 0; fclose(f); }
        if (!name[0]) usleep(20000);
    }
    return name[0] ? open(name, O_RDWR | O_NOCTTY) : -1;
}

static void transmit(int seconds)
{
    long long t = now_ms();
    for (int k = 0; k < seconds * 50; k++) {
        int16_t pcm[160];
        for (int i = 0; i < 160; i++) pcm[i] = (int16_t)(10000 * sin(2 * M_PI * 1000 * (k * 160 + i) / 8000.0));
        rf_send(&L, pcm);
        t += 20;
        while (now_ms() < t) { rf_read(&L, now_ms()); rf_tick(&L, now_ms()); usleep(1000); }
    }
    rf_send(&L, NULL);
}

static void test_link(void)
{
    char dir[] = "/tmp/rfradioXXXXXX", out[1024];
    if (!mkdtemp(dir)) return;
    snprintf(ctlport, sizeof ctlport, "%d", 20000 + getpid() % 20000);
    pid_t pid = fork();
    if (pid == 0) {
        int nul = open("/dev/null", O_WRONLY);
        if (!getenv("RFVERBOSE")) dup2(nul, 1);
        execl(rfradio, rfradio, dir, "-c", ctlport, "-i", "2345678", (char *)NULL);
        _exit(127);
    }
    int fd = open_cable(dir);
    CHECK(fd >= 0, "the stand-in radio's terminal");
    if (fd < 0) { kill(pid, SIGTERM); return; }
    L.on_link = on_link; L.on_view = on_view; L.on_cos = on_cos; L.on_pcm = on_pcm;
    long long t0 = now_ms();
    rf_start(&L, fd, now_ms());
    run(15000, is_up);
    CHECK(is_up(), "up with a view: %s %s", rf_state_name(L.state), L.why);
    CHECK(!strcmp(L.board, "DM-32UV") && L.dmr_id == 2345678, "a DM-32UV, DMR ID %u", L.dmr_id);
    CHECK(!strcmp(L.view.channel_name, "DMR Local") && !strcmp(L.view.mode, "dmr") && L.view.rx_hz == 438800000, "its channel: %s", L.view.channel_name);
    run(1500, NULL);
    CHECK(L.view.target_id == 9 && L.view.battery_pct == 87, "talk target %u, battery %d", L.view.target_id, L.view.battery_pct);
    printf("ok link: up in %lld ms, %s, ID %u, %s %s %s\n", now_ms() - t0, L.board, L.dmr_id, L.view.zone_name, L.view.channel_name, L.view.mode);

    /* requests */
    rf_radio8(&L, RF_OP_CHANNEL_STEP, 1);
    run(1500, NULL);
    CHECK(!strcmp(L.view.channel_name, "DMR UK Wide"), "channel up: %s", L.view.channel_name);
    run(4000, NULL);
    CHECK(L.view.target_id == 2350 && !strcmp(L.view.target_name, "UK Wide"), "its talk target: %u %s", L.view.target_id, L.view.target_name);
    rf_radio32(&L, RF_OP_DMR_TARGET, 91);
    run(4500, NULL);
    CHECK(L.view.target_id == 91, "talk target set: %u", L.view.target_id);
    rf_radio32(&L, RF_OP_VFO_SET, 145525000);
    run(1500, NULL);
    CHECK(L.view.vfo == 1 && L.view.rx_hz == 145525000, "the VFO: %d %lld", L.view.vfo, L.view.rx_hz);
    rf_radio16(&L, RF_OP_ZONE_POS, 0);
    run(1500, NULL);
    CHECK(!L.view.vfo && !strcmp(L.view.channel_name, "DMR Local"), "zone position 0: %s", L.view.channel_name);
    printf("ok requests: channel, talk target, VFO, zone position\n");

    /* a call heard */
    ctl("call 2345001 9 2 Alice", out, sizeof out);
    run(5000, call_over);
    double rms = heard_samples ? sqrt(heard_energy / heard_samples) : 0, hz = heard_samples ? heard_cross * 4000.0 / heard_samples : 0;
    CHECK(cos_on == 1 && cos_off == 1, "keyup on and off: %d %d", cos_on, cos_off);
    CHECK(heard >= 90 && heard <= 100, "frames heard: %d", heard);
    CHECK(rms > 5000 && fabs(hz - 1000) < 60, "the tone heard: rms %.0f, %.0f Hz", rms, hz);
    printf("ok heard: %d frames, rms %.0f, %.0f Hz\n", heard, rms, hz);
    run(1500, NULL);

    /* talking: the radio checks it */
    transmit(2);
    run(800, NULL);
    ctl("stats", out, sizeof out);
    CHECK(strstr(out, "tx DMR Local on dmr to TG 9: 10") || strstr(out, "tx DMR Local on dmr to TG 9: 9"), "the radio took it: %s", out);
    CHECK(strstr(out, "about 1000 Hz") || strstr(out, "about 99") || strstr(out, "about 100"), "and heard the tone: %s", out);
    /* one look during it, to see whether the radio took the frames: one that did answers nothing */
    CHECK(strstr(out, "ignored while transmitting 1;"), "one look while transmitting, unanswered: %s", out);
    CHECK(!L.tx_refused && !L.dmr_refused, "no refusal seen on DMR");
    printf("ok talked: %s\n", out);

    /* FM: refused by a radio without FM transmit audio, which still answers: one look during the transmission says so */
    rf_radio8(&L, RF_OP_CHANNEL_STEP, 2);
    run(1500, NULL);
    CHECK(!strcmp(L.view.mode, "fm"), "an FM channel: %s", L.view.channel_name);
    transmit(1);
    run(500, NULL);
    ctl("stats", out, sizeof out);
    CHECK(strstr(out, "refused 1;") != NULL, "FM transmit refused, once: %s", out);
    CHECK(L.tx_refused && L.fm_refused && !L.dmr_refused, "the refusal seen during it, as FM's: %d %d %d", L.tx_refused, L.fm_refused,
          L.dmr_refused);
    CHECK(L.view.usrp_have && L.view.usrp_refused == 1 && L.view.usrp_keyed && !L.view.usrp_tx,
          "usrp section: keyed %d tx %d refused %ld", L.view.usrp_keyed, L.view.usrp_tx, L.view.usrp_refused);
    printf("ok FM refused by the radio\n");

    /* FM taken by a radio with FM transmit audio: it transmits, answers nothing meanwhile, and nothing is refused */
    ctl("fm accept", out, sizeof out);
    transmit(2);
    run(800, NULL);
    ctl("stats", out, sizeof out);
    CHECK(strstr(out, "on fm to ") != NULL && (strstr(out, "about 1000 Hz") || strstr(out, "about 99") || strstr(out, "about 100")),
          "FM taken: %s", out);
    CHECK(strstr(out, "refused 1;") != NULL, "no more refusals: %s", out);
    CHECK(!L.tx_refused, "no refusal seen");
    CHECK(strstr(out, "ignored while transmitting 2;") != NULL, "one look, unanswered (the DMR one before it too): %s", out);
    ctl("fm refuse", out, sizeof out);
    printf("ok FM taken by the radio\n");

    /* the radio hangs up; a new link */
    ctl("kick", out, sizeof out);
    run(3000, is_failed);
    CHECK(L.state == RF_FAILED, "the hang-up seen: %s", rf_state_name(L.state));
    views = 0;
    rf_start(&L, fd, now_ms());
    run(15000, is_up);
    CHECK(is_up(), "a new link: %s", L.why);
    rf_stop(&L);
    run(500, NULL);
    printf("ok hang-up and a new link\n");
    close(fd);
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) {}
}

int main(int argc, char **argv)
{
    test_adpcm();
    test_checksums();
    test_ppp(0);
    test_ppp(1);
    if (argc > 1) {
        snprintf(rfradio, sizeof rfradio, "%s", argv[1]);
        test_link();
    }
    printf("test_rfoundry: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
