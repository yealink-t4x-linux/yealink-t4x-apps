/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ubersdr: one UberSDR session, in one thread: the sdr_ubersdr service
 * (sdr.h). Moved here from the UberSDR app's net.c, with its sound now
 * decoded here (Opus, from the app's audio.c) and handed to the caller's
 * sink rather than written to the phone's sound ring.
 * It asks /connection whether the
 * receiver will have us, opens the audio and control socket and the spectrum
 * socket, then polls both and the command pipe until something closes or the
 * UI stops it. Commands from the UI are queued and wake the poll through the
 * pipe, so a tune never blocks the screen.
 *
 * The session's UUID is fresh for every attempt: the receiver invalidates one
 * when its socket closes. A drop is retried once, after a short pause; a
 * refusal or a stop is not retried.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <opus/opus.h>
#include "sdr.h"
#include "ubersdr.h"


#define CONNECT_PAUSE_MS 3000
#define POLL_MS 200
#define CMD_MAX 32

enum { CMD_TUNE = 1, CMD_ZOOM, CMD_PAN, CMD_MUTE };

typedef struct cmd {
    int type;
    long long frequency;
    char mode[8];
    int low, high;
    double bin_hz;
    int muted;
} cmd;

/* the sound: a 21-byte little-endian header, then an Opus packet */
#define AUDIO_HEADER 21
#define MAX_FRAME 5760          /* samples a channel: 120 ms at 48 kHz */
#define NO_READING (-900.0f)    /* below this is the -999 no-reading sentinel */

typedef struct sdr_session uber_net;

struct sdr_session {
    struct sdr_session_head head;
    pthread_t thread;
    pthread_mutex_t lock;
    int stop;
    int pipefd[2];
    int muted;
    cmd q[CMD_MAX];
    int qhead, qtail;
    sdr_address inst;
    char password[128];
    sdr_params p;
    sdr_spectrum *sp;
    sdr_sink sink;
    sdr_state *st;
    /* the sound, on the session's thread only */
    OpusDecoder *dec;
    int dec_ch;
    int16_t pcm[MAX_FRAME * 2];
    int16_t mono[MAX_FRAME];
};

/* ---------- time, random, encoding ---------- */

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void random_bytes(unsigned char *p, size_t n)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    if (fd >= 0) {
        while (got < n) {
            ssize_t r = read(fd, p + got, n - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        close(fd);
    }
    if (got < n) {
        static unsigned long long seed;
        if (!seed) seed = (unsigned long long)now_ms() ^ (unsigned long long)getpid();
        for (; got < n; got++) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            p[got] = (unsigned char)(seed >> 33);
        }
    }
}

static void make_uuid(char out[37])
{
    unsigned char b[16];
    random_bytes(b, sizeof b);
    b[6] = (unsigned char)((b[6] & 0x0F) | 0x40);
    b[8] = (unsigned char)((b[8] & 0x3F) | 0x80);
    snprintf(out, 37,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
             b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

static void url_encode(const char *s, char *out, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *s && o + 4 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = 0;
}

/* the password as JSON sees it: 0, or -1 when it will not fit */
static int json_escape(const char *in, char *out, size_t n)
{
    size_t o = 0;
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '"' || c == '\\') {
            if (o + 2 >= n) return -1;
            out[o++] = '\\';
            out[o++] = (char)c;
        } else if (c < 32) {
            if (o + 2 >= n) return -1;
            out[o++] = ' ';
        } else {
            if (o + 1 >= n) return -1;
            out[o++] = (char)c;
        }
    }
    out[o] = 0;
    return 0;
}

/* ---------- the flat JSON this app reads ---------- */

static const char *after_key(const char *json, const char *key)
{
    char pat[48];
    if (!json || strlen(key) + 3 > sizeof pat) return NULL;
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static int json_str(const char *json, const char *key, char *out, size_t n)
{
    const char *p = after_key(json, key);
    size_t o = 0;
    if (!p || *p != '"') return 0;
    p++;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\') {
            char e = *p++;
            if (e == 'n' || e == 'r' || e == 't') c = ' ';
            else if (e == 'u' && isxdigit((unsigned char)p[0])) {
                p += 4;
                c = '?';
            } else c = e;
        }
        if ((unsigned char)c < 32 || (unsigned char)c > 126) c = '?';
        if (o + 1 < n) out[o++] = c;
    }
    out[o] = 0;
    return 1;
}

static int json_ll(const char *json, const char *key, long long *out)
{
    const char *p = after_key(json, key);
    char *end = NULL;
    if (!p) return 0;
    long long v = strtoll(p, &end, 10);
    if (end == p) return 0;
    *out = v;
    return 1;
}

/* 1 true, 0 false, -1 not there or not a bool */
static int json_bool(const char *json, const char *key)
{
    const char *p = after_key(json, key);
    if (!p) return -1;
    if (!strncmp(p, "true", 4)) return 1;
    if (!strncmp(p, "false", 5)) return 0;
    return -1;
}

/* ---------- the state, under its lock ---------- */

/* -1 leaves a field as it was; status and error may be NULL. */
static void st_set(sdr_state *st, int connecting, int connected, int refused,
                   int audio_ok, int spec_ok, const char *status, const char *error)
{
    pthread_mutex_lock(&st->lock);
    if (connecting >= 0) st->connecting = connecting;
    if (connected >= 0) st->connected = connected;
    if (refused >= 0) st->refused = refused;
    if (audio_ok >= 0) st->audio_ok = audio_ok;
    if (spec_ok >= 0) st->spec_ok = spec_ok;
    if (status) snprintf(st->status, sizeof st->status, "%s", status);
    if (error) snprintf(st->error, sizeof st->error, "%s", error);
    pthread_mutex_unlock(&st->lock);
}

static int stopping(uber_net *n)
{
    int s;
    pthread_mutex_lock(&n->lock);
    s = n->stop;
    pthread_mutex_unlock(&n->lock);
    return s;
}

/* ---------- the command pipe ---------- */

static void wake(uber_net *n)
{
    char b = 1;
    ssize_t r = write(n->pipefd[1], &b, 1);
    (void)r;   /* full: a wake is already waiting */
}

static int push_locked(uber_net *n, const cmd *c)
{
    int next = (n->qtail + 1) % CMD_MAX;
    if (next == n->qhead) return -1;
    n->q[n->qtail] = *c;
    n->qtail = next;
    return 0;
}

static void drain_pipe(uber_net *n)
{
    char b[64];
    for (;;) {
        ssize_t r = read(n->pipefd[0], b, sizeof b);
        if (r > 0) continue;
        if (r < 0 && errno == EINTR) continue;
        break;
    }
}

static int next_cmd(uber_net *n, cmd *c)
{
    int got = 0;
    pthread_mutex_lock(&n->lock);
    if (n->qhead != n->qtail) {
        *c = n->q[n->qhead];
        n->qhead = (n->qhead + 1) % CMD_MAX;
        got = 1;
    }
    pthread_mutex_unlock(&n->lock);
    return got;
}

static int apply_cmd(uber_ws *ws, const cmd *c)
{
    char msg[256];
    switch (c->type) {
    case CMD_TUNE:
        snprintf(msg, sizeof msg,
                 "{\"type\":\"tune\",\"frequency\":%lld,\"mode\":\"%s\","
                 "\"bandwidthLow\":%d,\"bandwidthHigh\":%d}",
                 c->frequency, c->mode, c->low, c->high);
        break;
    case CMD_ZOOM:
        snprintf(msg, sizeof msg,
                 "{\"type\":\"zoom\",\"frequency\":%lld,\"binBandwidth\":%.6g}",
                 c->frequency, c->bin_hz);
        break;
    case CMD_PAN:
        snprintf(msg, sizeof msg, "{\"type\":\"pan\",\"frequency\":%lld}", c->frequency);
        break;
    case CMD_MUTE:
        snprintf(msg, sizeof msg, "{\"type\":\"set_mute\",\"muted\":%s}",
                 c->muted ? "true" : "false");
        break;
    default:
        return 0;
    }
    return ws_send_text(ws, msg, strlen(msg));
}

/* ---------- what the sockets say ---------- */

static void error_text(uber_net *n, const char *json)
{
    char msg[160], line[192];
    if (!json_str(json, "error", msg, sizeof msg) || !msg[0]) return;
    snprintf(line, sizeof line, "Error: %s", msg);
    st_set(n->st, -1, -1, -1, -1, -1, line, msg);
}

static void audio_json(uber_net *n, const char *json)
{
    char type[24];
    if (!json_str(json, "type", type, sizeof type)) return;
    if (!strcmp(type, "status")) {
        long long f = 0;
        char mode[16] = "", line[96];
        json_ll(json, "frequency", &f);
        json_str(json, "mode", mode, sizeof mode);
        if (f > 0 && mode[0]) {
            for (char *m = mode; *m; m++) *m = (char)toupper((unsigned char)*m);
            snprintf(line, sizeof line, "%.3f MHz %s", (double)f / 1e6, mode);
        } else if (f > 0) {
            snprintf(line, sizeof line, "%.3f MHz", (double)f / 1e6);
        } else {
            snprintf(line, sizeof line, "Connected");
        }
        st_set(n->st, -1, -1, -1, -1, -1, line, "");
    } else if (!strcmp(type, "mute_updated")) {
        int muted = json_bool(json, "muted");
        st_set(n->st, -1, -1, -1, -1, -1, muted > 0 ? "Muted" : "Unmuted", "");
    } else if (!strcmp(type, "error")) {
        error_text(n, json);
    }
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float rdf32(const unsigned char *p)
{
    uint32_t u = rd32(p);
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

/* The decoder follows the header's channel count, at the rate the sink wants. */
static OpusDecoder *decoder(uber_net *n, int channels)
{
    int err = 0;
    if (n->dec && n->dec_ch == channels) return n->dec;
    if (n->dec) {
        opus_decoder_destroy(n->dec);
        n->dec = NULL;
        n->dec_ch = 0;
    }
    n->dec = opus_decoder_create(n->sink.rate, channels, &err);
    if (!n->dec || err != OPUS_OK) {
        n->dec = NULL;
        return NULL;
    }
    n->dec_ch = channels;
    return n->dec;
}

/* One binary frame from the audio socket: the header's channel count, power
 * and noise in dBFS (the timestamp and source rate are not needed: the
 * packet says what it is), then Opus. The level goes to the sink first; the
 * sound, mixed to mono, after. -999 in either is the receiver having no
 * reading. */
static void audio_frame(uber_net *n, const unsigned char *data, size_t len)
{
    int channels, got, i;
    float power, noise;
    OpusDecoder *dec;

    if (!data || len <= AUDIO_HEADER) return;
    channels = data[12];
    power = rdf32(data + 13);
    noise = rdf32(data + 17);
    if (channels != 1 && channels != 2) return;
    if (n->sink.level) n->sink.level(n->sink.ctx, power > NO_READING && noise > NO_READING, power, noise);
    if (!n->sink.pcm) return;
    dec = decoder(n, channels);
    if (!dec) return;
    got = opus_decode(dec, data + AUDIO_HEADER, (opus_int32)(len - AUDIO_HEADER), n->pcm, MAX_FRAME, 0);
    if (got <= 0) return;
    if (channels == 2) {
        for (i = 0; i < got; i++)
            n->mono[i] = (int16_t)(((int)n->pcm[2 * i] + n->pcm[2 * i + 1]) / 2);
    } else {
        memcpy(n->mono, n->pcm, (size_t)got * sizeof n->mono[0]);
    }
    n->sink.pcm(n->sink.ctx, n->mono, got);
}

static void audio_cb(void *ctx, int binary, const unsigned char *data, size_t len)
{
    uber_net *n = ctx;
    if (binary) audio_frame(n, data, len);
    else audio_json(n, (const char *)data);
}

static void spec_cb(void *ctx, int binary, const unsigned char *data, size_t len)
{
    uber_net *n = ctx;
    if (binary) ubersdr_spectrum_frame(n->sp, data, len);
    else error_text(n, (const char *)data);
}

/* ---------- the address ---------- */

static int base_url(const sdr_address *inst, char *out, size_t n)
{
    const char *u = inst->url;
    while (*u == ' ' || *u == '\t') u++;
    if (!*u) {
        if (!inst->host[0] || inst->port <= 0) return -1;
        snprintf(out, n, "%s://%s:%d", inst->tls ? "https" : "http", inst->host, inst->port);
    } else if (!strstr(u, "://")) {
        snprintf(out, n, "http://%s", u);
    } else {
        snprintf(out, n, "%s", u);
    }
    size_t l = strlen(out);
    while (l > 0 && (out[l - 1] == '/' || out[l - 1] == ' ' || out[l - 1] == '\t')) out[--l] = 0;
    return l > 8 ? 0 : -1;
}

static void ws_url(const char *base, char *out, size_t n)
{
    if (!strncasecmp(base, "https://", 8)) snprintf(out, n, "wss://%s", base + 8);
    else if (!strncasecmp(base, "http://", 7)) snprintf(out, n, "ws://%s", base + 7);
    else snprintf(out, n, "%s", base);
}

/* ---------- one session ---------- */

/* 0 when the session ended by itself (a refusal or a stop), 1 when a drop
 * might be worth one more try. */
static int run_session(uber_net *n)
{
    char base[256], wsbase[256], audio_url[768], spec_url[768], uuid[37];
    char post[320], body[256], esc[256], query[320], bin[64];
    char err[128] = "";
    int status = 0;
    char *answer = NULL;
    size_t alen = 0;
    sdr_params p;

    st_set(n->st, 1, 0, 0, 0, 0, "Connecting", "");
    pthread_mutex_lock(&n->lock);
    p = n->p;
    pthread_mutex_unlock(&n->lock);
    if (!p.mode[0]) snprintf(p.mode, sizeof p.mode, "usb");
    if (base_url(&n->inst, base, sizeof base) < 0) {
        st_set(n->st, 0, 0, 0, 0, 0, "No address", "The receiver has no address");
        return 0;
    }
    ws_url(base, wsbase, sizeof wsbase);
    make_uuid(uuid);

    if (n->password[0]) {
        if (json_escape(n->password, esc, sizeof esc) < 0) {
            st_set(n->st, 0, 0, 0, 0, 0, "Password too long", "The password will not fit");
            return 0;
        }
        snprintf(body, sizeof body, "{\"user_session_id\":\"%s\",\"password\":\"%s\"}", uuid, esc);
    } else {
        snprintf(body, sizeof body, "{\"user_session_id\":\"%s\"}", uuid);
    }
    snprintf(post, sizeof post, "%s/connection", base);

    if (http_post_json_status(post, body, &status, &answer, &alen, err, sizeof err) < 0) {
        st_set(n->st, 0, 0, 0, 0, 0, "No connection", err);
        return 1;
    }

    int allowed = json_bool(answer, "allowed");
    char reason[160] = "";
    json_str(answer, "reason", reason, sizeof reason);
    http_free(answer);
    answer = NULL;
    if (allowed <= 0) {
        if (!reason[0]) {
            if (status == 403) snprintf(reason, sizeof reason, "The receiver refused");
            else if (status == 429) snprintf(reason, sizeof reason, "Too many sessions: wait a moment");
            else if (status) snprintf(reason, sizeof reason, "Refused (HTTP %d)", status);
            else snprintf(reason, sizeof reason, "Refused");
        }
        st_set(n->st, 0, 0, 1, 0, 0, reason, reason);
        return 0;
    }
    st_set(n->st, 1, 1, 0, 0, 0, "Connected", "");

    query[0] = 0;
    if (n->password[0]) {
        char pw[256];
        url_encode(n->password, pw, sizeof pw);
        snprintf(query, sizeof query, "&password=%s", pw);
    }
    snprintf(audio_url, sizeof audio_url,
             "%s/ws?frequency=%lld&mode=%s&bandwidthLow=%d&bandwidthHigh=%d"
             "&user_session_id=%s&format=opus&version=2%s",
             wsbase, p.frequency, p.mode, p.bw_low, p.bw_high, uuid, query);
    bin[0] = 0;
    if (p.bin_hz > 0) snprintf(bin, sizeof bin, "&bin_bandwidth=%.6g", p.bin_hz);
    snprintf(spec_url, sizeof spec_url,
             "%s/ws/user-spectrum?user_session_id=%s&mode=binary8&frequency=%lld%s%s",
             wsbase, uuid, p.center, bin, query);

    uber_ws *audio = ws_open(audio_url, http_agent(), n->password, err, sizeof err);
    if (!audio) {
        st_set(n->st, 0, 0, 0, 0, 0, "Audio socket failed", err);
        return 1;
    }
    uber_ws *spec = ws_open(spec_url, http_agent(), n->password, err, sizeof err);
    if (!spec) {
        ws_close(audio);
        st_set(n->st, 0, 0, 0, 0, 0, "Spectrum socket failed", err);
        return 1;
    }
    st_set(n->st, 0, 1, 0, 1, 1, "Receiving", "");
    if (stopping(n)) {
        ws_close(spec);
        ws_close(audio);
        st_set(n->st, 0, 0, -1, 0, 0, "Stopped", "");
        return 0;
    }

    /* a muted session says so from the start; unmuted is the server's default */
    pthread_mutex_lock(&n->lock);
    int muted = n->muted;
    pthread_mutex_unlock(&n->lock);
    if (muted) {
        cmd m = {0};
        m.type = CMD_MUTE;
        m.muted = 1;
        if (apply_cmd(audio, &m) < 0) err[0] = 0;
    }

    int lost = 0;
    char why[128] = "";
    while (!stopping(n) && !lost) {
        struct pollfd pfd[3] = {
            {ws_fd(audio), POLLIN, 0},
            {ws_fd(spec), POLLIN, 0},
            {n->pipefd[0], POLLIN, 0},
        };
        int r = poll(pfd, 3, POLL_MS);
        if (r < 0) {
            if (errno == EINTR) continue;
            snprintf(why, sizeof why, "Poll failed");
            lost = 1;
            break;
        }
        if (r == 0) continue;
        if (pfd[2].revents) drain_pipe(n);
        if (pfd[0].revents) {
            if (ws_read(audio, audio_cb, n) < 0) {
                snprintf(why, sizeof why, "Audio socket closed");
                lost = 1;
            }
        }
        if (!lost && pfd[1].revents) {
            if (ws_read(spec, spec_cb, n) < 0) {
                snprintf(why, sizeof why, "Spectrum socket closed");
                lost = 1;
            }
        }
        cmd c;
        while (!lost && !stopping(n) && next_cmd(n, &c)) {
            uber_ws *to = (c.type == CMD_ZOOM || c.type == CMD_PAN) ? spec : audio;
            if (apply_cmd(to, &c) < 0) {
                snprintf(why, sizeof why, "Cannot send");
                lost = 1;
            }
        }
    }

    ws_close(spec);
    ws_close(audio);
    if (stopping(n)) {
        st_set(n->st, 0, 0, -1, 0, 0, "Stopped", "");
        return 0;
    }
    st_set(n->st, 0, 0, -1, 0, 0, "Connection lost", why);
    return 1;
}

/* Wait ms, or less when the UI stops us. 1 when stopped. */
static int wait_stop(uber_net *n, int ms)
{
    long long deadline = now_ms() + ms;
    while (now_ms() < deadline) {
        if (stopping(n)) return 1;
        struct pollfd p = {n->pipefd[0], POLLIN, 0};
        int r = poll(&p, 1, 100);
        if (r > 0) drain_pipe(n);
    }
    return stopping(n);
}

static void *run(void *arg)
{
    uber_net *n = arg;
    int again = run_session(n);
    if (again && !stopping(n)) {
        if (!wait_stop(n, CONNECT_PAUSE_MS)) {
            run_session(n);
            return NULL;
        }
    }
    if (stopping(n)) st_set(n->st, 0, 0, -1, 0, 0, "Stopped", "");
    return NULL;
}

/* ---------- the service's calls ---------- */

static uber_net *net_start(const sdr_address *inst, const char *password, const sdr_params *p,
                           sdr_spectrum *sp, const sdr_sink *sink, sdr_state *st)
{
    uber_net *n = calloc(1, sizeof *n);
    if (!n) return NULL;
    pthread_mutex_init(&n->lock, NULL);
    n->pipefd[0] = n->pipefd[1] = -1;
    n->inst = *inst;
    if (password) snprintf(n->password, sizeof n->password, "%s", password);
    n->p = *p;
    for (char *m = n->p.mode; *m; m++) {
        if (!isalnum((unsigned char)*m)) {
            snprintf(n->p.mode, sizeof n->p.mode, "usb");
            break;
        }
    }
    n->head.svc = &sdr_ubersdr;
    n->sp = sp;
    if (sink) n->sink = *sink;
    if (n->sink.rate != 8000 && n->sink.rate != 12000 && n->sink.rate != 16000 && n->sink.rate != 24000 && n->sink.rate != 48000)
        n->sink.rate = 16000;
    n->st = st;
    if (pipe(n->pipefd) < 0) {
        pthread_mutex_destroy(&n->lock);
        free(n);
        return NULL;
    }
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(n->pipefd[i], F_GETFL);
        fcntl(n->pipefd[i], F_SETFL, fl | O_NONBLOCK);
        fcntl(n->pipefd[i], F_SETFD, FD_CLOEXEC);
    }
    if (pthread_create(&n->thread, NULL, run, n) != 0) {
        close(n->pipefd[0]);
        close(n->pipefd[1]);
        pthread_mutex_destroy(&n->lock);
        free(n);
        return NULL;
    }
    return n;
}

static void net_stop(uber_net *n)
{
    if (!n) return;
    pthread_mutex_lock(&n->lock);
    n->stop = 1;
    pthread_mutex_unlock(&n->lock);
    wake(n);
    pthread_join(n->thread, NULL);
    close(n->pipefd[0]);
    close(n->pipefd[1]);
    if (n->dec) opus_decoder_destroy(n->dec);
    pthread_mutex_destroy(&n->lock);
    free(n);
}

static int net_tune(uber_net *n, long long frequency, const char *mode, int low, int high)
{
    if (!n || frequency <= 0 || !mode || !*mode) return -1;
    if (strlen(mode) >= sizeof n->p.mode) return -1;
    for (const char *m = mode; *m; m++)
        if (!isalnum((unsigned char)*m)) return -1;
    cmd c = {0};
    c.type = CMD_TUNE;
    c.frequency = frequency;
    snprintf(c.mode, sizeof c.mode, "%s", mode);
    c.low = low;
    c.high = high;
    pthread_mutex_lock(&n->lock);
    n->p.frequency = frequency;
    n->p.bw_low = low;
    n->p.bw_high = high;
    snprintf(n->p.mode, sizeof n->p.mode, "%s", mode);
    int r = push_locked(n, &c);
    pthread_mutex_unlock(&n->lock);
    if (r == 0) wake(n);
    return r;
}

static int net_zoom(uber_net *n, long long center, double bin_hz)
{
    if (!n || center <= 0 || bin_hz < 0) return -1;
    cmd c = {0};
    c.type = CMD_ZOOM;
    c.frequency = center;
    c.bin_hz = bin_hz;
    pthread_mutex_lock(&n->lock);
    n->p.center = center;
    n->p.bin_hz = bin_hz;
    int r = push_locked(n, &c);
    pthread_mutex_unlock(&n->lock);
    if (r == 0) wake(n);
    return r;
}

static int net_pan(uber_net *n, long long center)
{
    if (!n || center <= 0) return -1;
    cmd c = {0};
    c.type = CMD_PAN;
    c.frequency = center;
    pthread_mutex_lock(&n->lock);
    n->p.center = center;
    int r = push_locked(n, &c);
    pthread_mutex_unlock(&n->lock);
    if (r == 0) wake(n);
    return r;
}

static int net_mute(uber_net *n, int muted)
{
    if (!n) return -1;
    cmd c = {0};
    c.type = CMD_MUTE;
    c.muted = muted ? 1 : 0;
    pthread_mutex_lock(&n->lock);
    n->muted = c.muted;
    int r = push_locked(n, &c);
    pthread_mutex_unlock(&n->lock);
    if (r == 0) wake(n);
    return r;
}

const sdr_service sdr_ubersdr = {
    "ubersdr", "UberSDR", net_start, net_stop, net_tune, net_zoom, net_pan, net_mute,
    "https://instances.ubersdr.org/api/instances", instances_fetch,
};
