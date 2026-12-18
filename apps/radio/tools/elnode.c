// SPDX-License-Identifier: AGPL-3.0-or-later
/* elnode: a small EchoLink addressing server and node for testing the Radio
 * app, never for use on the real network. It speaks what ../echolink.h
 * describes, on this PC's ports.
 *
 *   elnode [-d DIRPORT] [-p NODEPORT] [-c CTLPORT] [-w PASSWORD]
 *   elnode ctl [-c CTLPORT] COMMAND...      send it a command, print the answer
 *
 * The addressing server, TCP DIRPORT (default 5200): "l" logs a station in
 * ("OK", or "NO" for the wrong password); "V" looks up a station: the node
 * itself, *ELTEST* (node 9999) at 127.0.0.1, or "0" for any other.
 *
 * The node, UDP NODEPORT and the next (default 5198): a QSO with a station
 * that has logged in, as the EchoLink test server does: what it sends is
 * played back to it a second after it stops. Each over is checked: audio
 * packets of four GSM frames from the station's SSRC, sequence numbers with
 * none missing, 80 ms apart on average, each frame GSM's and at least half
 * of them not silent. One line says what it found. It answers the station's
 * SDES with its own and station information, and forgets a station silent
 * for 60 s or that says BYE.
 *
 * Commands, on 127.0.0.1 CTLPORT (default 5299):
 *   call FILE        FILE (8000 Hz 16-bit speech) as GSM, to the station
 *   chat TEXT        a chat line to the station
 *   bye              BYE to the station
 *   offline on|off   the node not logged in: looked up as "0"
 *   mute on|off      stop answering and sending anything, as if it had gone
 *   stats            logins, the station, packets, the last over checked
 * Every line it prints starts with "elnode:" and goes to stdout. */
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../echolink.h"
#include "gsm.h"

#define NODE "*ELTEST*"
#define NODE_NUMBER 9999
#define MAXPKTS 4500              /* kept for playing back: 6 minutes */
#define MAXLOGINS 8

static int rtp, rtcp, dir, ctl, muted, offline;
static char password[64] = "passw0rd";
static char logins[MAXLOGINS][16];
static int nlogins;
static unsigned long rx_pkts, tx_pkts;
static char last_check[320] = "none";
static uint32_t my_ssrc;
static uint16_t my_seq;

/* the station in a QSO with us */
static struct {
    int used;
    char call[16], name[48];
    struct sockaddr_in rtp, rtcp;  /* where to send */
    int have_rtp;
    long long last;
} st;

/* an over coming in */
static struct {
    int active, n, gaps, bad_frames, loud, frames, other_ssrc;
    uint16_t next_seq;
    uint32_t ssrc;
    long long t0, t_last;
    gsm dec;
    uint8_t (*keep)[EL_FRAMES][EL_GSM_BYTES];
} in;

/* packets going out */
static struct {
    int active, n, at;
    long long next;
    uint8_t (*pkts)[EL_FRAMES][EL_GSM_BYTES];
} out;

/* the addressing server's one connection at a time */
static struct {
    int fd;
    char b[512];
    int n;
    long long t0;
} con = {-1, "", 0, 0};

static long long now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("elnode: ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static void to(int fd, const struct sockaddr_in *a, const void *p, int n)
{
    if (muted) return;
    sendto(fd, p, (size_t)n, 0, (const struct sockaddr *)a, sizeof *a);
    tx_pkts++;
}

static int logged_in(const char *call)
{
    for (int i = 0; i < nlogins; i++) if (!strcmp(logins[i], call)) return 1;
    return 0;
}

static void hello(void)
{
    uint8_t b[600];
    int len = el_sdes_pack(b, sizeof b, NODE, "Test node", my_ssrc, "elnode");
    to(rtcp, &st.rtcp, b, len);
    if (st.have_rtp) {
        len = el_info_pack(b, sizeof b, "\r" NODE "\rTest node\rWelcome to the test node\r", my_ssrc);
        to(rtp, &st.rtp, b, len);
    }
}

/* ---------- the addressing server ---------- */

static void dir_answer(void)
{
    char reply[256];
    con.b[con.n] = 0;
    if (con.b[0] == 'l') {
        /* lCALL \xac\xac PASSWORD \r STATUS \r LOCATION \r */
        char *sep = strstr(con.b, "\xac\xac"), *cr = sep ? strchr(sep, '\r') : NULL;
        char call[16] = "", pass[64] = "", status[32] = "";
        if (sep && cr) {
            snprintf(call, sizeof call, "%.*s", (int)(sep - con.b - 1), con.b + 1);
            snprintf(pass, sizeof pass, "%.*s", (int)(cr - sep - 2), sep + 2);
            char *cr2 = strchr(cr + 1, '\r');
            if (cr2) snprintf(status, sizeof status, "%.*s", (int)(cr2 - cr - 1), cr + 1);
        }
        int ok = call[0] && !strcmp(pass, password);
        say("login %s %s: %s", call, status, ok ? "good" : "refused");
        if (ok && !strncmp(status, "OFF", 3)) {
            for (int i = 0; i < nlogins; i++) if (!strcmp(logins[i], call)) { memmove(logins[i], logins[i + 1], sizeof logins[0] * (size_t)(nlogins - i - 1)); nlogins--; break; }
        } else if (ok && !logged_in(call) && nlogins < MAXLOGINS) {
            snprintf(logins[nlogins++], sizeof logins[0], "%s", call);
        }
        snprintf(reply, sizeof reply, ok ? "OK 2.6\n" : "NO\n");
    } else if (con.b[0] == 'V') {
        char call[32];
        snprintf(call, sizeof call, "%.*s", (int)strcspn(con.b + 1, "\r\n"), con.b + 1);
        if (!strcmp(call, NODE) && !offline) snprintf(reply, sizeof reply, "%s\nTest node [ON 12:00]\n%d\n127.0.0.1\n", NODE, NODE_NUMBER);
        else snprintf(reply, sizeof reply, "0");
        say("lookup %s: %s", call, reply[0] == '0' ? "not online" : "127.0.0.1");
    } else {
        snprintf(reply, sizeof reply, "?");
    }
    if (!muted) { ssize_t w = send(con.fd, reply, strlen(reply), MSG_NOSIGNAL); (void)w; }
    close(con.fd);
    con.fd = -1;
}

/* a whole request: a login has its three \r, a lookup its line end */
static int dir_whole(void)
{
    if (con.n < 1) return 0;
    if (con.b[0] == 'l') {
        int k = 0;
        for (int i = 0; i < con.n; i++) k += con.b[i] == '\r';
        return k >= 3;
    }
    return memchr(con.b, '\n', (size_t)con.n) || memchr(con.b, '\r', (size_t)con.n);
}

/* ---------- the node ---------- */

static void over_end(void)
{
    if (!in.active) return;
    long long ms = (in.t_last - in.t0) / 1000;
    double gap = in.n > 1 ? (double)ms / (in.n - 1) : 0;
    int good = in.n >= 3 && in.gaps == 0 && in.bad_frames == 0 && in.other_ssrc == 0 && gap > 70 && gap < 90 &&
               in.loud * 2 >= in.frames;
    snprintf(last_check, sizeof last_check,
             "over from %s: %s; %d packets, %.1f ms apart, sequence gaps %d, bad frames %d, other SSRC %d, speech in %d of %d frames",
             st.call, good ? "GOOD" : "BAD", in.n, gap, in.gaps, in.bad_frames, in.other_ssrc, in.loud, in.frames);
    say("%s", last_check);
    /* played back a second later, as the test server does */
    if (in.n > 0) {
        free(out.pkts);
        out.pkts = in.keep;
        in.keep = NULL;
        out.n = in.n;
        out.at = 0;
        out.active = 1;
        out.next = now_us() + 1000000;
    }
    free(in.keep);
    in.keep = NULL;
    if (in.dec) gsm_destroy(in.dec);
    in.dec = NULL;
    in.active = 0;
}

static void audio(const uint8_t *b, int len, long long now)
{
    uint8_t g[EL_FRAMES][EL_GSM_BYTES];
    uint16_t seq;
    uint32_t ssrc;
    if (el_audio_unpack(b, len, &seq, &ssrc, g) < 0) return;
    if (out.active) return;   /* playing back: not listening */
    if (!in.active) {
        memset(&in, 0, sizeof in);
        in.active = 1;
        in.ssrc = ssrc;
        in.next_seq = seq;
        in.t0 = now;
        in.dec = gsm_create();
        in.keep = malloc(sizeof *in.keep * MAXPKTS);
        say("over from %s", st.call);
    }
    if (ssrc != in.ssrc) in.other_ssrc++;
    if (seq != in.next_seq) in.gaps++;
    in.next_seq = (uint16_t)(seq + 1);
    for (int i = 0; i < EL_FRAMES; i++) {
        gsm_signal pcm[EL_SAMPLES];
        in.frames++;
        if ((g[i][0] >> 4) != 0xD || gsm_decode(in.dec, g[i], pcm) < 0) { in.bad_frames++; continue; }
        long long e = 0;
        for (int k = 0; k < EL_SAMPLES; k++) e += (long long)pcm[k] * pcm[k];
        if (e / EL_SAMPLES > 100 * 100) in.loud++;
    }
    if (in.keep && in.n < MAXPKTS) memcpy(in.keep[in.n], g, sizeof g);
    in.n++;
    in.t_last = now;
}

static void packet(int fd, const uint8_t *b, int len, const struct sockaddr_in *a, long long now)
{
    rx_pkts++;
    if (muted) return;
    if (fd == rtcp) {
        struct el_peer who;
        enum el_rtcp t = el_rtcp_parse(b, len, &who);
        if (t == EL_RTCP_SDES && !strcmp(who.note, "OPEN")) return;   /* as the addressing server would take it */
        if (t == EL_RTCP_BYE) {
            if (st.used) say("%s said BYE", st.call);
            over_end();
            st.used = 0;
            return;
        }
        if (t != EL_RTCP_SDES || !who.callsign[0]) return;
        if (!logged_in(who.callsign)) { say("%s is not logged in: not answered", who.callsign); return; }
        if (!st.used || strcmp(st.call, who.callsign)) {
            memset(&st, 0, sizeof st);
            st.used = 1;
            snprintf(st.call, sizeof st.call, "%s", who.callsign);
            snprintf(st.name, sizeof st.name, "%s", who.name);
            st.rtcp = *a;
            say("QSO with %s (%s)", st.call, st.name);
        }
        if (!st.have_rtp) st.rtcp = *a;   /* until its RTP port is known; then the next one */
        st.last = now;
        hello();
        return;
    }
    if (!st.used || a->sin_addr.s_addr != st.rtcp.sin_addr.s_addr) return;
    st.last = now;
    if (!st.have_rtp) {
        st.rtp = *a;
        st.have_rtp = 1;
        st.rtcp = *a;
        st.rtcp.sin_port = htons((uint16_t)(ntohs(a->sin_port) + 1));
        hello();
    }
    char text[EL_TEXT_MAX];
    enum el_text k = el_text_parse(b, len, text, sizeof text);
    if (k == EL_TEXT_CHAT) say("chat from %s: %s", st.call, text);
    else if (k == EL_TEXT_NONE) audio(b, len, now);
}

static void play_tick(long long now)
{
    while (out.active && now >= out.next) {
        uint8_t p[EL_AUDIO_LEN];
        if (st.used && st.have_rtp) {
            el_audio_pack(p, my_seq++, my_ssrc, (const uint8_t (*)[EL_GSM_BYTES])out.pkts[out.at]);
            to(rtp, &st.rtp, p, EL_AUDIO_LEN);
        }
        out.next += 80000;
        if (++out.at >= out.n) { out.active = 0; say("played %d packets", out.n); }
    }
}

static void command(char *cmd, char *reply, size_t rn)
{
    /* the command, and the rest of the line as its argument */
    char *argv[2] = {0};
    int argc = 0;
    cmd[strcspn(cmd, "\n")] = 0;
    argv[0] = cmd;
    char *sp = strchr(cmd, ' ');
    if (sp) { *sp = 0; argv[1] = sp + 1; }
    argc = !cmd[0] ? 0 : argv[1] && argv[1][0] ? 2 : 1;
    if (!argc) { snprintf(reply, rn, "no command"); return; }
    if (!strcmp(argv[0], "mute") && argc > 1) { muted = !strcmp(argv[1], "on"); snprintf(reply, rn, "mute %s", muted ? "on" : "off"); }
    else if (!strcmp(argv[0], "offline") && argc > 1) { offline = !strcmp(argv[1], "on"); snprintf(reply, rn, "offline %s", offline ? "on" : "off"); }
    else if (!strcmp(argv[0], "bye")) {
        uint8_t b[28];
        if (!st.used) { snprintf(reply, rn, "no station"); return; }
        el_bye_pack(b, my_ssrc);
        to(rtcp, &st.rtcp, b, 28);
        say("BYE to %s", st.call);
        st.used = 0;
        snprintf(reply, rn, "bye");
    } else if (!strcmp(argv[0], "chat") && argc > 1) {
        uint8_t b[600];
        char t[400];
        snprintf(t, sizeof t, "%s>%s\r", NODE, argv[1]);
        if (!st.used || !st.have_rtp) { snprintf(reply, rn, "no station"); return; }
        to(rtp, &st.rtp, b, el_info_pack(b, sizeof b, t, my_ssrc));
        snprintf(reply, rn, "chat sent");
    } else if (!strcmp(argv[0], "call") && argc > 1) {
        FILE *f = fopen(argv[1], "rb");
        if (!f) { snprintf(reply, rn, "cannot read %s", argv[1]); return; }
        free(out.pkts);
        out.pkts = malloc(sizeof *out.pkts * MAXPKTS);
        gsm enc = gsm_create();
        int n = 0;
        gsm_signal pcm[EL_SAMPLES * EL_FRAMES];
        while (n < MAXPKTS && fread(pcm, sizeof pcm, 1, f) == 1) {
            for (int i = 0; i < EL_FRAMES; i++) gsm_encode(enc, pcm + i * EL_SAMPLES, out.pkts[n][i]);
            n++;
        }
        gsm_destroy(enc);
        fclose(f);
        out.n = n;
        out.at = 0;
        out.active = n > 0;
        out.next = now_us();
        snprintf(reply, rn, "playing %d packets (%.1f s) to %s", n, n * 0.08, st.used ? st.call : "nobody");
    } else if (!strcmp(argv[0], "stats")) {
        snprintf(reply, rn, "logins %d, station %s, rx %lu, tx %lu, last: %s", nlogins, st.used ? st.call : "none", rx_pkts, tx_pkts, last_check);
    } else {
        snprintf(reply, rn, "unknown command");
    }
}

static int bind_sock(const char *addr, int port, int type)
{
    int s = socket(AF_INET, type, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, addr, &a.sin_addr);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); exit(1); }
    if (type == SOCK_STREAM) listen(s, 4);
    return s;
}

static int ctl_client(int port, int argc, char **argv)
{
    char msg[512] = "", reply[700];
    for (int i = 0; i < argc; i++) {
        strncat(msg, argv[i], sizeof msg - strlen(msg) - 2);
        if (i + 1 < argc) strcat(msg, " ");
    }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    sendto(s, msg, strlen(msg), 0, (struct sockaddr *)&a, sizeof a);
    struct pollfd p = {s, POLLIN, 0};
    if (poll(&p, 1, 3000) <= 0) { fprintf(stderr, "no answer\n"); return 1; }
    ssize_t r = recv(s, reply, sizeof reply - 1, 0);
    if (r < 0) return 1;
    reply[r] = 0;
    printf("%s\n", reply);
    return 0;
}

int main(int argc, char **argv)
{
    int dport = EL_DIR_PORT, nport = EL_PORT, ctlport = 5299, i = 1, client = 0;
    if (argc > 1 && !strcmp(argv[1], "ctl")) { client = 1; i = 2; }
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-d") && i + 1 < argc) dport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) nport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) ctlport = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-w") && i + 1 < argc) snprintf(password, sizeof password, "%s", argv[++i]);
        else { fprintf(stderr, "usage: elnode [-d DIRPORT] [-p NODEPORT] [-c CTLPORT] [-w PASSWORD] | elnode ctl [-c CTLPORT] COMMAND\n"); return 2; }
    }
    if (client) return ctl_client(ctlport, argc - i, argv + i);
    srand((unsigned)time(NULL));
    my_ssrc = (uint32_t)rand();
    dir = bind_sock("127.0.0.1", dport, SOCK_STREAM);
    rtp = bind_sock("127.0.0.1", nport, SOCK_DGRAM);
    rtcp = bind_sock("127.0.0.1", nport + 1, SOCK_DGRAM);
    ctl = bind_sock("127.0.0.1", ctlport, SOCK_DGRAM);
    say("%s: addressing server on %d, node on %d and %d, commands on 127.0.0.1:%d", NODE, dport, nport, nport + 1, ctlport);
    for (;;) {
        struct pollfd p[5] = {{dir, POLLIN, 0}, {rtp, POLLIN, 0}, {rtcp, POLLIN, 0}, {ctl, POLLIN, 0}, {con.fd, POLLIN, 0}};
        poll(p, con.fd >= 0 ? 5 : 4, out.active ? 5 : 100);
        long long now = now_us();
        if ((p[0].revents & POLLIN) && con.fd < 0) {
            con.fd = accept(dir, NULL, NULL);
            con.n = 0;
            con.t0 = now;
        }
        for (int k = 1; k <= 2; k++)
            if (p[k].revents & POLLIN) {
                uint8_t b[1500];
                struct sockaddr_in a;
                socklen_t al = sizeof a;
                ssize_t r = recvfrom(p[k].fd, b, sizeof b, 0, (struct sockaddr *)&a, &al);
                if (r > 0) packet(p[k].fd, b, (int)r, &a, now);
            }
        if (p[3].revents & POLLIN) {
            char b[512], reply[700];
            struct sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t r = recvfrom(ctl, b, sizeof b - 1, 0, (struct sockaddr *)&a, &al);
            if (r > 0) {
                b[r] = 0;
                command(b, reply, sizeof reply);
                sendto(ctl, reply, strlen(reply), 0, (struct sockaddr *)&a, al);
            }
        }
        if (con.fd >= 0 && (p[4].revents & (POLLIN | POLLHUP))) {
            ssize_t r = recv(con.fd, con.b + con.n, sizeof con.b - 1 - (size_t)con.n, 0);
            if (r <= 0) { close(con.fd); con.fd = -1; }
            else if ((con.n += (int)r) && dir_whole()) dir_answer();
        }
        if (con.fd >= 0 && now - con.t0 > 5000000) { close(con.fd); con.fd = -1; }
        if (in.active && now - in.t_last > 1000000) over_end();
        play_tick(now);
        if (st.used && now - st.last > 60000000) { say("%s timed out", st.call); st.used = 0; }
    }
}
