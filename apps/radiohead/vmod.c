// SPDX-License-Identifier: AGPL-3.0-or-later
/* vmod: codec modules (vmod.h, MODULES.md). */
#include "vmod.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "jw.h"
#include "t48.h"

static const struct vmod_codec codecs[] = {
    {"codec2-3200", 8},   /* M17 */
    {"dmr-ambe", 9},      /* DMR, and YSF's V/D mode 2 */
    {"dstar-ambe", 9},    /* D-STAR */
};

const struct vmod_codec *vmod_codec_find(const char *name)
{
    for (size_t i = 0; i < sizeof codecs / sizeof codecs[0]; i++)
        if (!strcmp(codecs[i].name, name)) return &codecs[i];
    return NULL;
}

/* ---------- finding them ---------- */

static int read_file(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t got = 0;
    ssize_t r;
    while (got + 1 < n && (r = read(fd, buf + got, n - 1 - got)) > 0) got += (size_t)r;
    close(fd);
    buf[got] = 0;
    return (int)got;
}

/* A module's settings, from its manifest's "settings" as the phone reads them (a default
 * that is a number or true or false as text), each the owner's value if the phone handed
 * RadioHead one as "<id>:<key>" (firmware level 13), else the default. Too many to fit: none. */
static void take_settings(struct vmod_info *m, const char *buf, const char *e)
{
    const char *list = t48_json_get(buf, e, "settings");
    m->settings[0] = 0;
    if (!t48_json_first(list, e)) return;
    struct jw w;
    jw_init(&w, m->settings, sizeof m->settings);
    jw_obj(&w);
    for (const char *v = t48_json_first(list, e); v; v = t48_json_next(v, e)) {
        char key[48], def[160] = "", full[112];
        const char *d = t48_json_get(v, e, "default");
        double num;
        if (!t48_json_str(t48_json_get(v, e, "key"), e, key, sizeof key) || !key[0] || strchr(key, '=')) continue;
        if (!t48_json_str(d, e, def, sizeof def)) {
            if (t48_json_num(d, e, &num)) snprintf(def, sizeof def, "%g", num);
            else if (d) snprintf(def, sizeof def, "%s", t48_json_true(d, e) ? "true" : "false");
        }
        snprintf(full, sizeof full, "%s:%s", m->id, key);
        jw_kstr(&w, key, t48_setting(full, def));
    }
    jw_obj_end(&w);
    if (w.err) m->settings[0] = 0;
}

/* one module's folder: a codec module if its manifest says "radio": { "role": "codec", ... } */
static int take(const char *dir, struct vmod_info *m)
{
    char path[320], buf[8192], role[16] = "", exec[128] = "";
    memset(m, 0, sizeof *m);
    snprintf(path, sizeof path, "%s/manifest.json", dir);
    int n = read_file(path, buf, sizeof buf);
    if (n <= 0) return 0;
    const char *e = buf + n;
    if (!jr_whole(buf, e)) return 0;
    const char *r = t48_json_get(buf, e, "radio");
    if (!r || !jr_str(r, e, "role", role, sizeof role) || strcmp(role, "codec")) return 0;
    if (jr_int_or(r, e, "protocol", VMOD_PROTOCOL) != VMOD_PROTOCOL) return 0;
    if (!jr_str(buf, e, "exec", exec, sizeof exec) || !exec[0] || strchr(exec, '/')) return 0;
    jr_str(buf, e, "id", m->id, sizeof m->id);
    if (!jr_str(buf, e, "name", m->name, sizeof m->name)) snprintf(m->name, sizeof m->name, "%s", m->id);
    jr_str(buf, e, "version", m->version, sizeof m->version);
    snprintf(m->dir, sizeof m->dir, "%s", dir);
    snprintf(m->exec, sizeof m->exec, "%s/%s", dir, exec);
    for (const char *v = t48_json_first(t48_json_get(r, e, "codecs"), e); v && m->ncodecs < VMOD_CODECS; v = t48_json_next(v, e))
        if (t48_json_str(v, e, m->codecs[m->ncodecs], sizeof m->codecs[0]) && vmod_codec_find(m->codecs[m->ncodecs])) m->ncodecs++;
    take_settings(m, buf, e);
    return m->ncodecs > 0;
}

int vmod_scan(const char *modules, struct vmod_info *out, int max)
{
    int n = 0;
    if (!modules) return 0;
    const char *p = modules;
    while (*p && n < max) {
        const char *c = strchr(p, ':');
        size_t len = c ? (size_t)(c - p) : strlen(p);
        char dir[256];
        if (len > 0 && len < sizeof dir) {
            memcpy(dir, p, len);
            dir[len] = 0;
            if (take(dir, &out[n])) n++;
        }
        if (!c) break;
        p = c + 1;
    }
    return n;
}

const struct vmod_info *vmod_find(const struct vmod_info *all, int n, const char *codec)
{
    for (int i = 0; i < n; i++)
        for (int k = 0; k < all[i].ncodecs; k++)
            if (!strcmp(all[i].codecs[k], codec)) return &all[i];
    return NULL;
}

/* ---------- running one ---------- */

int vmod_slowest(struct vmod *v)
{
    int ms = (int)(v->slowest_us / 1000);
    v->slowest_us = 0;
    return ms;
}

const char *vmod_state_name(enum vmod_state st)
{
    static const char *n[] = {"closed", "starting", "opening", "ready", "failed"};
    return st <= VMOD_FAILED ? n[st] : "?";
}

void vmod_init(struct vmod *v)
{
    vmod_pcm_fn p = v->on_pcm;
    vmod_bits_fn b = v->on_bits;
    vmod_state_fn s = v->on_state;
    void *ctx = v->ctx;
    memset(v, 0, sizeof *v);
    v->fd = -1;
    v->pid = -1;
    v->on_pcm = p; v->on_bits = b; v->on_state = s; v->ctx = ctx;
}

static void reap(struct vmod *v)
{
    if (v->pid > 0) {
        kill(v->pid, SIGKILL);
        waitpid(v->pid, NULL, 0);
    }
    v->pid = -1;
}

void vmod_stop(struct vmod *v)
{
    if (v->fd >= 0) close(v->fd);
    v->fd = -1;
    reap(v);
    v->state = VMOD_CLOSED;
    v->inflight[0] = v->inflight[1] = 0;
    v->opened = 0;
}

static void fail(struct vmod *v, const char *why)
{
    vmod_stop(v);
    v->state = VMOD_FAILED;
    if (v->on_state) v->on_state(v->ctx, VMOD_FAILED, why);
}

static int send_json(struct vmod *v, const char *s)
{
    if (v->fd < 0) return -1;
    return send(v->fd, s, strlen(s), MSG_NOSIGNAL | MSG_DONTWAIT) < 0 ? -1 : 0;
}

int vmod_start(struct vmod *v, const struct vmod_info *m, const char *codec, long long now_us)
{
    const struct vmod_codec *c = vmod_codec_find(codec);
    vmod_stop(v);
    vmod_init(v);
    snprintf(v->name, sizeof v->name, "%s", m->id);
    snprintf(v->codec, sizeof v->codec, "%s", codec);
    snprintf(v->settings, sizeof v->settings, "%s", m->settings);
    if (!c) { fail(v, "unknown codec"); return -1; }
    v->bytes = c->bytes;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) { fail(v, "socketpair"); return -1; }
    /* The program runs as we do, in its folder, the socket on descriptor 3 and
     * nothing else of ours open: fork, then only what is safe before exec, so
     * its environment is made here. */
    extern char **environ;
    int ne = 0;
    while (environ[ne]) ne++;
    char **envp = calloc((size_t)ne + 2, sizeof *envp);
    if (!envp) { close(sv[0]); close(sv[1]); fail(v, "out of memory"); return -1; }
    int k = 0;
    for (int i = 0; i < ne; i++) if (strncmp(environ[i], "RADIO_MODULE_FD=", 16)) envp[k++] = environ[i];
    static char envfd[] = "RADIO_MODULE_FD=3";
    envp[k++] = envfd;
    envp[k] = NULL;
    char *argv[] = {(char *)m->exec, NULL};
    pid_t pid = fork();
    if (pid < 0) { free(envp); close(sv[0]); close(sv[1]); fail(v, "fork"); return -1; }
    if (pid == 0) {
        int fd = sv[1];
        if (fd != 3) { if (dup2(fd, 3) < 0) _exit(127); }
        else fcntl(3, F_SETFD, 0);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0 && nul != 0) { dup2(nul, 0); close(nul); }
        for (int i = 4; i < 1024; i++) close(i);
        if (chdir(m->dir) < 0) _exit(127);
        signal(SIGPIPE, SIG_DFL);
        execve(m->exec, argv, envp);
        _exit(127);
    }
    free(envp);
    close(sv[1]);
    fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK);
    v->fd = sv[0];
    v->pid = pid;
    v->state = VMOD_STARTING;
    v->deadline_us = now_us + VMOD_REGISTER_MS * 1000LL;
    if (v->on_state) v->on_state(v->ctx, VMOD_STARTING, m->id);
    return 0;
}

static void open_channels(struct vmod *v, long long now_us)
{
    char b[160];
    for (int ch = 0; ch < 2; ch++) {
        snprintf(b, sizeof b, "{\"type\":\"open\",\"channel\":%d,\"codec\":\"%s\"}", ch, v->codec);
        if (send_json(v, b) < 0) { fail(v, "the module has gone"); return; }
    }
    v->state = VMOD_OPENING;
    v->deadline_us = now_us + VMOD_ACK_MS * 1000LL;
}

static int frame_out(struct vmod *v, int kind, int ch, const void *data, size_t n, long long now_us)
{
    if (v->state != VMOD_READY || v->inflight[ch] >= VMOD_INFLIGHT) return -1;
    uint8_t b[4 + VMOD_SAMPLES * 2];
    b[0] = (uint8_t)kind;
    b[1] = (uint8_t)ch;
    b[2] = (uint8_t)(v->seq[ch] & 0xFF);
    b[3] = (uint8_t)(v->seq[ch] >> 8);
    memcpy(b + 4, data, n);
    if (send(v->fd, b, 4 + n, MSG_NOSIGNAL | MSG_DONTWAIT) < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return -1;
        fail(v, "the module has gone");
        return -1;
    }
    v->seq[ch]++;
    v->sent_at[ch][v->inflight[ch]++] = now_us;
    return 0;
}

int vmod_encode(struct vmod *v, const int16_t *pcm, long long now_us)
{
    if (!v->enc_ok) return -1;
    uint8_t le[VMOD_SAMPLES * 2];
    for (int i = 0; i < VMOD_SAMPLES; i++) { le[2 * i] = (uint8_t)(pcm[i] & 0xFF); le[2 * i + 1] = (uint8_t)((uint16_t)pcm[i] >> 8); }
    return frame_out(v, VMOD_K_ENCODE, VMOD_ENC, le, sizeof le, now_us);
}

int vmod_decode(struct vmod *v, const uint8_t *bits, long long now_us)
{
    if (!v->dec_ok) return -1;
    return frame_out(v, VMOD_K_DECODE, VMOD_DEC, bits, (size_t)v->bytes, now_us);
}

int vmod_reset(struct vmod *v)
{
    if (v->state != VMOD_READY || !v->dec_ok) return -1;
    return send_json(v, "{\"type\":\"reset\",\"channel\":1}");
}

/* the register: the codec must be there, with what the manifest promised */
static void on_register(struct vmod *v, const char *b, const char *e, long long now_us)
{
    char role[16] = "", t[24];
    if (jr_int_or(b, e, "protocol", -1) != VMOD_PROTOCOL) { fail(v, "speaks another protocol"); return; }
    if (!jr_str(b, e, "role", role, sizeof role) || strcmp(role, "codec")) { fail(v, "is not a codec module"); return; }
    jr_str(b, e, "version", v->version, sizeof v->version);
    for (const char *c = t48_json_first(t48_json_get(b, e, "codecs"), e); c; c = t48_json_next(c, e)) {
        if (!jr_str(c, e, "codec", t, sizeof t) || strcmp(t, v->codec)) continue;
        v->enc_ok = jr_bool_or(c, e, "encode", 0);
        v->dec_ok = jr_bool_or(c, e, "decode", 0);
    }
    if (!v->enc_ok && !v->dec_ok) { fail(v, "does not offer the codec"); return; }
    /* its settings, before anything is opened: a module that does not know the message ignores it */
    if (v->settings[0]) {
        char b[1100];
        snprintf(b, sizeof b, "{\"type\":\"settings\",\"values\":%s}", v->settings);
        if (send_json(v, b) < 0) { fail(v, "the module has gone"); return; }
    }
    open_channels(v, now_us);
}

static void on_json(struct vmod *v, const char *b, size_t n, long long now_us)
{
    const char *e = b + n;
    char type[16] = "", code[32] = "";
    if (!jr_whole(b, e) || !jr_str(b, e, "type", type, sizeof type)) { fail(v, "sent something not JSON"); return; }
    if (!strcmp(type, "register")) {
        if (v->state != VMOD_STARTING) { fail(v, "registered twice"); return; }
        on_register(v, b, e, now_us);
        return;
    }
    int ch = (int)jr_int_or(b, e, "channel", -1);
    if (!strcmp(type, "ack") && v->state == VMOD_OPENING && (ch == 0 || ch == 1)) {
        v->opened |= 1 << ch;
        if (v->opened == 3) {
            v->state = VMOD_READY;
            v->deadline_us = 0;
            if (v->on_state) v->on_state(v->ctx, VMOD_READY, v->version);
            if (v->enc_ok) {   /* silence, for whoever pads a last packet */
                int16_t zero[VMOD_SAMPLES] = {0};
                v->want_silence = vmod_encode(v, zero, now_us) == 0;
            }
        }
        return;
    }
    if (!strcmp(type, "nak")) {
        jr_str(b, e, "code", code, sizeof code);
        if (v->state == VMOD_OPENING) { fail(v, code[0] ? code : "refused the codec"); return; }
        return;   /* a refused reset: the decoder carries on */
    }
    if (!strcmp(type, "ack")) return;   /* a reset */
    /* anything else is ignored, so later versions can add messages */
}

static void on_frame(struct vmod *v, const uint8_t *b, size_t n, long long now_us)
{
    int ch = b[1];
    if ((b[0] != VMOD_K_ENCODED && b[0] != VMOD_K_DECODED) || (ch != VMOD_ENC && ch != VMOD_DEC) ||
        (b[0] == VMOD_K_ENCODED) != (ch == VMOD_ENC) || v->inflight[ch] <= 0) {
        fail(v, "sent a frame not asked for");
        return;
    }
    uint16_t seq = (uint16_t)(b[2] | b[3] << 8);
    if (seq != (uint16_t)(v->seq[ch] - v->inflight[ch])) { fail(v, "answered out of order"); return; }
    if (now_us - v->sent_at[ch][0] > v->slowest_us) v->slowest_us = now_us - v->sent_at[ch][0];
    memmove(&v->sent_at[ch][0], &v->sent_at[ch][1], sizeof v->sent_at[ch][0] * (size_t)(VMOD_INFLIGHT - 1));
    v->inflight[ch]--;
    const uint8_t *p = b + 4;
    size_t len = n - 4;
    if (ch == VMOD_ENC) {
        if (len != 0 && len != (size_t)v->bytes) { fail(v, "sent a frame of the wrong size"); return; }
        v->frames_in++;
        if (v->want_silence) {
            v->want_silence = 0;
            if (len) { memcpy(v->silence, p, len); v->silence_ok = 1; }
            return;
        }
        if (len && v->on_bits) v->on_bits(v->ctx, VMOD_ENC, p, (int)len);
    } else {
        if (len != 0 && len != VMOD_SAMPLES * 2) { fail(v, "sent speech of the wrong length"); return; }
        v->frames_out++;
        if (!len) return;   /* a frame it could not decode */
        int16_t pcm[VMOD_SAMPLES];
        for (int i = 0; i < VMOD_SAMPLES; i++) pcm[i] = (int16_t)(p[2 * i] | p[2 * i + 1] << 8);
        if (v->on_pcm) v->on_pcm(v->ctx, VMOD_DEC, pcm, VMOD_SAMPLES);
    }
}

int vmod_read(struct vmod *v, long long now_us)
{
    uint8_t b[4096];
    for (int k = 0; k < 64 && v->fd >= 0; k++) {
        ssize_t n = recv(v->fd, b, sizeof b - 1, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
            fail(v, "the module has gone");
            return -1;
        }
        if (n == 0) { fail(v, "the module has gone"); return -1; }
        if (b[0] == '{') { b[n] = 0; on_json(v, (const char *)b, (size_t)n, now_us); }
        else if (n >= 4) on_frame(v, b, (size_t)n, now_us);
        else { fail(v, "sent a message too short"); return -1; }
        if (v->state == VMOD_FAILED || v->state == VMOD_CLOSED) return -1;
    }
    return 0;
}

void vmod_tick(struct vmod *v, long long now_us)
{
    if (v->state == VMOD_CLOSED || v->state == VMOD_FAILED) return;
    if (v->pid > 0) {
        int st;
        if (waitpid(v->pid, &st, WNOHANG) == v->pid) {
            v->pid = -1;
            fail(v, "the module has gone");
            return;
        }
    }
    if (v->deadline_us && now_us > v->deadline_us) {
        fail(v, v->state == VMOD_STARTING ? "did not register" : "did not open the codec");
        return;
    }
    for (int ch = 0; ch < 2; ch++)
        if (v->inflight[ch] > 0 && now_us - v->sent_at[ch][0] > VMOD_FRAME_MS * 1000LL) {
            fail(v, "too slow: no answer in a second");
            return;
        }
}
