// SPDX-License-Identifier: AGPL-3.0-or-later
/* svc: the radio service. See svc.h; the protocol is RADIO-DESIGN.md's.
 *
 * One setup so far: DMR over IP. The network client (net.c, module
 * "mmdvm-net") is the device, an AMBE chip (ambe.c, module "ambe") is the
 * codec, and DMR (here, and dmr.c) is the mode. The modules are linked in
 * rather than separate processes for now, each behind its own file.
 *
 * PTT: IDLE -> RX -> KEYING -> TX -> RX. KEYING lasts until the first voice
 * burst has gone to the master, which proves the vocoder and the link; TX is
 * shown only then. Releasing, a lost heartbeat, the transmit timeout, a lost
 * link or vocoder, disabling TX and leaving the app all end it. */
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "ambe.h"
#include "audio.h"
#include "codeplug.h"
#include "dmr.h"
#include "ipc.h"
#include "jw.h"
#include "net.h"
#include "svc.h"
#include "t48.h"

#define PROTO_VERSION 1
#define HEARTBEAT_MS 600
#define KEYING_MS 1000            /* the device confirming TX */
#define CALL_GAP_MS 1500          /* no burst for this long: the call has ended */
#define RECENT 10                 /* calls kept for a UI that comes back */
#define CH_ENC 0                  /* vocoder channels: one to encode, one to decode */
#define CH_DEC 2

enum { P_IDLE, P_RX, P_KEYING, P_TX, P_ERROR };
static const char *ptt_names[] = {"idle", "rx", "keying", "tx", "error"};
static const char *route_names[] = {"speaker", "handset", "headset"};

static struct {
    struct ipc ui, host;
    int ui_hello;
    struct codeplug cp;
    char cp_path[512];
    struct stat cp_st;            /* the file as last read or written: another change is someone else's */
    int cp_watch;                 /* inotify on the code plug's folder: the kernel says when a file lands there; -1 without */
    int cp_pending;               /* it has changed, and is to be read once not transmitting */
    int cp_readonly;              /* it did not load and could not be moved aside: never saved over */
    int selected;
    /* the current values: from a memory, perhaps changed */
    char server[CP_ID];
    int kind;
    uint32_t dmr_id;
    int slot;
    int memory, modified;
    int revision;
    int tx_enabled;
    /* PTT */
    int ptt, need_release, paused;
    long long hb_deadline, keying_deadline, tx_deadline, tx_t0;
    char reason[24], reason_text[48];
    /* the link */
    struct net net;
    enum net_link link;
    char link_code[24], link_text[48];
    /* the vocoder */
    struct ambe ambe;
    int ambe_fd, port_pending;
    long long port_next;
    /* audio */
    int route, volume;
    long long volume_save;        /* us: when the volume changed is saved; 0: nothing to save */
    /* a call being received */
    struct {
        int active, id;
        uint32_t stream, src, dst;
        int slot, priv;
        long long start, last;
    } rx;
    int next_call_id;
    char recent[RECENT][1024];
    int nrecent;
    /* a call being sent */
    struct {
        int ending, taken, pending, place, qn;
        uint32_t stream;
        long long t0;             /* the frame clock: one frame each 20 ms from here */
        uint8_t q[3][DMR_AMBE];
        uint8_t frag[4][4];
        struct dmr_lc lc;
        unsigned long bursts;
        int peak;                 /* the loudest frame, 0 to 100 */
        int meter;                /* the loudest sample since the last status */
        long long meter_at;       /* when the level was last sent */
    } tx;
    int status_dirty, form_dirty;
} S;

static long long now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    /* one write a line: the shell writes to the same log */
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    int n = snprintf(b, sizeof b, "radio: ");
    n += vsnprintf(b + n, sizeof b - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    if (write(2, b, (size_t)n) < 0) { /* nowhere to say so */ }
}

/* ---------- sending ---------- */

static char out[IPC_MAX];

static void send_line(struct ipc *c, struct jw *w)
{
    int n = jw_line(w);
    if (n < 0) { logf_("message too long, not sent"); return; }
    ipc_send(c, w->b, (size_t)n, -1);
}

static void ack(long long seq)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    jw_obj(&w); jw_kstr(&w, "type", "ack"); jw_kint(&w, "seq", seq); jw_obj_end(&w);
    send_line(&S.ui, &w);
}

static void nak(long long seq, const char *code, const char *text)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    jw_obj(&w); jw_kstr(&w, "type", "nak"); jw_kint(&w, "seq", seq); jw_kstr(&w, "code", code); jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    send_line(&S.ui, &w);
}

static void host_send(const char *json)
{
    ipc_send(&S.host, json, strlen(json), -1);
}

static const char *server_name(const char *id)
{
    struct cp_server *s = cp_server(&S.cp, id);
    return s ? s->name : id;
}

static void contact_name(int kind, uint32_t id, char *buf, size_t n)
{
    const struct cp_contact *c = cp_contact_find(&S.cp, kind, id);
    if (c && c->name[0]) snprintf(buf, n, "%s", c->name);
    else if (kind == CP_GROUP) snprintf(buf, n, "TG %u", id);
    else snprintf(buf, n, "%u", id);
}

/* why TX would be refused now, or NULL */
static const char *tx_refusal(const char **text)
{
    if (!S.selected) { *text = "No radio"; return "device_lost"; }
    if (!S.tx_enabled) { *text = "TX disabled"; return "tx_disabled"; }
    if (S.ambe.state != AMBE_READY) { *text = "Vocoder missing"; return "vocoder_missing"; }
    if (S.link != NET_UP) { *text = "Not linked"; return "link_down"; }
    return NULL;
}

static void write_form(struct jw *w)
{
    char name[CP_NAME];
    jw_obj(w);
    jw_kstr(w, "type", "form");
    jw_kint(w, "revision", S.revision);
    jw_kstr(w, "tuning", "memory");
    struct cp_memory *m = cp_memory_number(&S.cp, S.memory);
    jw_key(w, "memory");
    if (m) {
        jw_obj(w);
        jw_kstr(w, "id", m->id); jw_kint(w, "number", m->number); jw_kstr(w, "name", m->name); jw_kbool(w, "modified", S.modified);
        jw_obj_end(w);
    } else {
        jw_null(w);
    }
    jw_key(w, "fields"); jw_arr(w);

    jw_obj(w);
    jw_kstr(w, "id", "server"); jw_kstr(w, "label", "Server"); jw_kstr(w, "role", "channel"); jw_kstr(w, "type", "choice");
    jw_kstr(w, "source", "servers"); jw_kstr(w, "value", S.server); jw_kstr(w, "value_label", server_name(S.server));
    jw_obj_end(w);

    jw_obj(w);
    jw_kstr(w, "id", "contact"); jw_kstr(w, "label", S.kind == CP_PRIVATE ? "Private call" : "Talkgroup");
    jw_kstr(w, "role", "destination"); jw_kstr(w, "type", "contact");
    jw_key(w, "kinds"); jw_arr(w); jw_str(w, "group"); jw_str(w, "private"); jw_arr_end(w);
    jw_kint(w, "min", 1); jw_kint(w, "max", 16777215);
    jw_key(w, "value"); jw_obj(w);
    jw_kstr(w, "kind", S.kind == CP_PRIVATE ? "private" : "group");
    jw_kint(w, "dmr_id", S.dmr_id);
    contact_name(S.kind, S.dmr_id, name, sizeof name);
    jw_kstr(w, "name", name);
    jw_obj_end(w);
    jw_obj_end(w);

    jw_obj(w);
    jw_kstr(w, "id", "slot"); jw_kstr(w, "label", "Slot"); jw_kstr(w, "role", "setting"); jw_kstr(w, "type", "integer");
    jw_kint(w, "min", 1); jw_kint(w, "max", 2); jw_kint(w, "value", S.slot);
    jw_obj_end(w);
    jw_arr_end(w);

    jw_key(w, "functions"); jw_arr(w);
    jw_obj(w);
    jw_kstr(w, "id", "reconnect"); jw_kstr(w, "label", "Reconnect"); jw_kbool(w, "enabled", S.selected);
    jw_kbool(w, "during_tx", 0);
    jw_obj_end(w);
    jw_arr_end(w);

    jw_key(w, "keypad"); jw_obj(w);
    jw_key(w, "idle"); jw_obj(w);
    jw_key(w, "memory"); jw_obj(w); jw_kstr(w, "action", "select_memory"); jw_obj_end(w);
    jw_key(w, "destination"); jw_obj(w); jw_kstr(w, "action", "enter"); jw_kstr(w, "field", "contact"); jw_obj_end(w);
    jw_obj_end(w);
    jw_obj_end(w);

    const char *text, *code = tx_refusal(&text);
    jw_key(w, "tx"); jw_obj(w);
    jw_kbool(w, "allowed", code == NULL);
    if (code) { jw_kstr(w, "code", code); jw_kstr(w, "text", text); }
    jw_obj_end(w);
    jw_obj_end(w);
}

static void write_status(struct jw *w)
{
    jw_obj(w);
    jw_kstr(w, "type", "status");
    jw_kstr(w, "ptt", ptt_names[S.ptt]);
    jw_kstr(w, "link", S.link == NET_UP ? "up" : S.link == NET_CONNECTING ? "connecting" : "down");
    if (S.link != NET_UP && S.link_code[0]) {
        jw_key(w, "link_reason"); jw_obj(w); jw_kstr(w, "code", S.link_code); jw_kstr(w, "text", S.link_text); jw_obj_end(w);
    }
    if (S.reason[0]) {
        jw_key(w, "reason"); jw_obj(w); jw_kstr(w, "code", S.reason); jw_kstr(w, "text", S.reason_text); jw_obj_end(w);
    }
    jw_key(w, "audio"); jw_obj(w);
    jw_kstr(w, "route", route_names[S.route]);
    jw_key(w, "routes"); jw_arr(w); for (int i = 0; i < 3; i++) jw_str(w, route_names[i]); jw_arr_end(w);
    jw_kint(w, "volume", S.volume); jw_kint(w, "volume_max", 15);
    jw_obj_end(w);
    jw_kstr(w, "vocoder", S.ambe.state == AMBE_READY ? "ready" : S.ambe_fd >= 0 ? "starting" : "missing");
    jw_kint(w, "tx_timeout", S.cp.tx_timeout);
    if (S.ptt == P_TX || S.ptt == P_KEYING) {
        jw_kint(w, "tx_ms", (now_us() - S.tx_t0) / 1000);
        /* what goes out, for a meter: the loudest sample since the last status, in dB below full scale */
        int db = S.tx.meter > 0 ? (int)lrint(20 * log10(S.tx.meter / 32767.0)) : -90;
        jw_kint(w, "tx_level_db", db < -90 ? -90 : db);
        S.tx.meter = 0;
    }
    jw_obj_end(w);
}

static void send_form(void)
{
    struct jw w;
    if (!S.ui_hello) return;
    jw_init(&w, out, sizeof out);
    write_form(&w);
    send_line(&S.ui, &w);
    S.form_dirty = 0;
}

static void send_status(void)
{
    struct jw w;
    if (!S.ui_hello) return;
    jw_init(&w, out, sizeof out);
    write_status(&w);
    send_line(&S.ui, &w);
    S.status_dirty = 0;
}

/* a call message, kept as the call's latest for a UI that comes back */
static void write_call(struct jw *w, const char *state)
{
    char src[48], dst[48], b[64];
    jw_obj(w);
    jw_kstr(w, "type", "call");
    jw_kstr(w, "state", state);
    jw_kint(w, "id", S.rx.id);
    jw_kstr(w, "device", "dmr-net");
    jw_kstr(w, "mode", "dmr");
    jw_kint(w, "ms", (S.rx.last - S.rx.start) / 1000);
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
    jw_kstr(w, "time", b);
    contact_name(CP_PRIVATE, S.rx.src, src, sizeof src);
    if (S.rx.priv) {
        if (S.rx.dst == S.cp.dmr_id) snprintf(dst, sizeof dst, "You");
        else contact_name(CP_PRIVATE, S.rx.dst, dst, sizeof dst);
    } else {
        contact_name(CP_GROUP, S.rx.dst, dst, sizeof dst);
    }
    jw_key(w, "items"); jw_arr(w);
    jw_obj(w); jw_kstr(w, "role", "source"); jw_kstr(w, "label", "Caller"); jw_kstr(w, "value", src); jw_obj_end(w);
    snprintf(b, sizeof b, "DMR ID %u", S.rx.src);
    jw_obj(w); jw_kstr(w, "role", "source_detail"); jw_kstr(w, "label", "DMR ID"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_obj(w); jw_kstr(w, "role", "destination"); jw_kstr(w, "label", S.rx.priv ? "Private call" : "Talkgroup");
    jw_kstr(w, "value", dst); jw_obj_end(w);
    snprintf(b, sizeof b, "%s call to %s", S.rx.priv ? "Private" : "Group", dst);
    jw_obj(w); jw_kstr(w, "role", "summary"); jw_kstr(w, "label", "Call"); jw_kstr(w, "value", b); jw_obj_end(w);
    if (S.rx.priv) snprintf(b, sizeof b, "Private");
    else snprintf(b, sizeof b, "TG %u", S.rx.dst);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Talkgroup"); jw_kstr(w, "value", b); jw_obj_end(w);
    snprintf(b, sizeof b, "Slot %d", S.rx.slot);
    jw_obj(w); jw_kstr(w, "role", "detail"); jw_kstr(w, "label", "Slot"); jw_kstr(w, "value", b); jw_obj_end(w);
    jw_arr_end(w);
    jw_key(w, "reply"); jw_obj(w);
    jw_key(w, "contact"); jw_obj(w);
    jw_kstr(w, "kind", S.rx.priv ? "private" : "group");
    jw_kint(w, "dmr_id", S.rx.priv ? S.rx.src : S.rx.dst);
    jw_obj_end(w);
    jw_kint(w, "slot", S.rx.slot);
    jw_obj_end(w);
    jw_obj_end(w);
}

static void send_call(const char *state)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    write_call(&w, state);
    if (!strcmp(state, "end") && jw_line(&w) > 0) {
        if (S.nrecent == RECENT) { memmove(S.recent[0], S.recent[1], sizeof S.recent[0] * (RECENT - 1)); S.nrecent--; }
        snprintf(S.recent[S.nrecent++], sizeof S.recent[0], "%s", out);
        if (S.ui_hello) ipc_send(&S.ui, out, strlen(out), -1);
        return;
    }
    if (S.ui_hello) send_line(&S.ui, &w);
}

static void send_state(void)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    jw_obj(&w);
    jw_kstr(&w, "type", "state");
    if (S.selected) { jw_kstr(&w, "device", "dmr-net"); jw_kstr(&w, "mode", "dmr"); }
    else { jw_key(&w, "device"); jw_null(&w); jw_key(&w, "mode"); jw_null(&w); }
    jw_kbool(&w, "tx_enabled", S.tx_enabled);
    if (S.selected) { jw_key(&w, "form"); write_form(&w); }
    jw_key(&w, "status"); write_status(&w);
    jw_key(&w, "call");
    if (S.rx.active) write_call(&w, "update");
    else jw_null(&w);
    jw_obj_end(&w);
    send_line(&S.ui, &w);
    for (int i = 0; i < S.nrecent; i++) ipc_send(&S.ui, S.recent[i], strlen(S.recent[i]), -1);
    S.status_dirty = S.form_dirty = 0;
}

static void set_reason(const char *code, const char *text)
{
    snprintf(S.reason, sizeof S.reason, "%s", code ? code : "");
    snprintf(S.reason_text, sizeof S.reason_text, "%s", text ? text : "");
    S.status_dirty = 1;
}

/* ---------- the network ---------- */

static void cp_remember(void)
{
    if (stat(S.cp_path, &S.cp_st) < 0) memset(&S.cp_st, 0, sizeof S.cp_st);
}

/* The app's own volume, 0 to 15 (level 10): the main thread tells the shell
 * (t48_sound_volume), and it is kept in the code plug's settings, saved a
 * moment after the last change and never while transmitting. */
#define VOLUME_DEFAULT 12   /* with the 4x gain in audio.c, as loud as Radio 0.2's default on the loudspeaker */
#define VOLUME_SAVE_US 2000000LL

static void volume_tell(void)
{
    char b[48];
    snprintf(b, sizeof b, "{\"type\":\"volume\",\"level\":%d}\n", S.volume);
    host_send(b);
}

static void save_codeplug(void)
{
    if (S.cp_readonly) return;
    int r = cp_save(&S.cp, S.cp_path);
    if (r == -2) {
        logf_("not saved: the code plug would be over %d KB", CP_FILE_MAX / 1024);
        set_reason("codeplug_full", "Code plug full: change not saved");
    }
    else if (r < 0) logf_("cannot save the code plug to %s", S.cp_path);
    cp_remember();
}

/* The code plug at start. One that does not load is never saved over: it is moved to
 * PATH.bad for the owner to put right, and the app starts from PATH.old if that loads,
 * else from the default, and says so. With no file at all, the default is written. */
static void codeplug_start(void)
{
    char err[128], bad[600], old[600], text[48];
    if (cp_load(&S.cp, S.cp_path, err, sizeof err) == 0) {
        if (S.cp.note[0]) { logf_("code plug: %s", S.cp.note); set_reason("codeplug_note", S.cp.note); }
        return;
    }
    if (access(S.cp_path, F_OK) != 0) {
        logf_("%s: %s; starting from the default", S.cp_path, err);
        cp_default(&S.cp);
        save_codeplug();
        return;
    }
    snprintf(bad, sizeof bad, "%s.bad", S.cp_path);
    snprintf(old, sizeof old, "%s.old", S.cp_path);
    if (rename(S.cp_path, bad) < 0) {
        /* cannot move it aside: run on the default and save nothing over it */
        logf_("%s: %s, and cannot move it aside (%s): starting from the default, not saved", S.cp_path, err, strerror(errno));
        cp_default(&S.cp);
        S.cp_readonly = 1;
        set_reason("codeplug_invalid", "Code plug not read: changes not saved");
        return;
    }
    char olderr[128];
    if (cp_load(&S.cp, old, olderr, sizeof olderr) == 0) {
        logf_("%s: %s; kept as %s, starting from %s", S.cp_path, err, bad, old);
        snprintf(text, sizeof text, "Code plug not read: the one before is used");
    } else {
        logf_("%s: %s; kept as %s, starting from the default", S.cp_path, err, bad);
        cp_default(&S.cp);
        snprintf(text, sizeof text, "Code plug not read: kept as .bad");
    }
    set_reason("codeplug_invalid", text);
    save_codeplug();
}

static void net_connect(void)
{
    struct cp_server *s = cp_server(&S.cp, S.server);
    struct net_cfg c;
    memset(&c, 0, sizeof c);
    if (!s) {
        net_stop(&S.net);
        snprintf(S.link_code, sizeof S.link_code, "unreachable");
        snprintf(S.link_text, sizeof S.link_text, "No server");
        S.link = NET_DOWN;
        S.status_dirty = 1;
        return;
    }
    snprintf(c.host, sizeof c.host, "%s", s->host);
    c.port = s->port;
    snprintf(c.password, sizeof c.password, "%s", s->password);
    c.id = S.cp.dmr_id;
    snprintf(c.callsign, sizeof c.callsign, "%s", S.cp.callsign);
    c.colour_code = 1;
    snprintf(c.options, sizeof c.options, "%s", s->options);
    logf_("connecting to %s (%s:%d) as %u", s->name, s->host, s->port, c.id);
    net_start(&S.net, &c, now_us());
}

static void tx_force_end(const char *code, const char *text);

static void on_link(void *ctx, enum net_link link, const char *code, const char *text)
{
    (void)ctx;
    S.link = link;
    snprintf(S.link_code, sizeof S.link_code, "%s", code ? code : "");
    snprintf(S.link_text, sizeof S.link_text, "%s", text ? text : "");
    logf_("link %s%s%s", link == NET_UP ? "up" : link == NET_CONNECTING ? "connecting" : "down", code ? ": " : "",
          code ? code : "");
    if (link != NET_UP && (S.ptt == P_KEYING || S.ptt == P_TX)) tx_force_end("link_lost", "Link lost");
    S.status_dirty = S.form_dirty = 1;
}

static void rx_end(void)
{
    if (!S.rx.active) return;
    send_call("end");
    logf_("call %d ended: %u to %u, %lld ms", S.rx.id, S.rx.src, S.rx.dst, (S.rx.last - S.rx.start) / 1000);
    S.rx.active = 0;
    S.status_dirty = 1;
}

static void on_dmrd(void *ctx, const struct hb_dmrd *d)
{
    (void)ctx;
    long long now = now_us();
    if (S.ptt == P_KEYING || S.ptt == P_TX || S.paused) return;
    if (S.rx.active && d->stream != S.rx.stream) {
        if (now - S.rx.last < CALL_GAP_MS * 1000LL && d->slot != S.rx.slot) return;   /* the other slot is busy: keep this call */
        rx_end();
    }
    int term = d->ftype == HB_FT_DATA_SYNC && d->dtype == DMR_DT_TERMINATOR;
    if (!S.rx.active) {
        if (term) return;   /* the end of a call we never heard */
        memset(&S.rx, 0, sizeof S.rx);
        S.rx.active = 1;
        S.rx.id = ++S.next_call_id;
        S.rx.stream = d->stream;
        S.rx.src = d->src; S.rx.dst = d->dst; S.rx.slot = d->slot; S.rx.priv = d->priv;
        S.rx.start = S.rx.last = now;
        play_flush();
        send_call("start");
        logf_("call %d: %u to %s%u slot %d", S.rx.id, d->src, d->priv ? "private " : "TG ", d->dst, d->slot);
        S.status_dirty = 1;
    }
    S.rx.last = now;
    if (term) { rx_end(); return; }
    if (d->ftype == HB_FT_VOICE || d->ftype == HB_FT_VOICE_SYNC) {
        uint8_t a[3][DMR_AMBE];
        dmr_get_ambe(d->burst, a);
        if (S.ambe.state == AMBE_READY)
            for (int i = 0; i < 3; i++) ambe_decode(&S.ambe, CH_DEC, a[i]);
    }
}

/* ---------- transmitting ---------- */

static void tx_send(int ftype, int dtype, const uint8_t *burst)
{
    struct hb_dmrd d;
    memset(&d, 0, sizeof d);
    d.src = S.cp.dmr_id;
    d.dst = S.dmr_id;
    d.slot = S.slot;
    d.priv = S.kind == CP_PRIVATE;
    d.ftype = ftype;
    d.dtype = dtype;
    d.stream = S.tx.stream;
    memcpy(d.burst, burst, DMR_BURST);
    net_send(&S.net, &d);
}

static void tx_burst(void)
{
    uint8_t b[DMR_BURST];
    dmr_make_voice(b, S.tx.place, (const uint8_t (*)[DMR_AMBE])S.tx.q, (const uint8_t (*)[4])S.tx.frag, 1);
    tx_send(S.tx.place == 0 ? HB_FT_VOICE_SYNC : HB_FT_VOICE, S.tx.place, b);
    S.tx.place = (S.tx.place + 1) % 6;
    S.tx.qn = 0;
    S.tx.bursts++;
    if (S.ptt == P_KEYING) {
        S.ptt = P_TX;
        S.tx_t0 = now_us();
        S.tx_deadline = S.tx_t0 + S.cp.tx_timeout * 1000000LL;
        logf_("TX confirmed");
        S.status_dirty = 1;
    }
}

static void tx_terminate(void)
{
    uint8_t b[DMR_BURST];
    dmr_make_lc_burst(b, &S.tx.lc, DMR_DT_TERMINATOR, 1);
    tx_send(HB_FT_DATA_SYNC, DMR_DT_TERMINATOR, b);
}

static void tx_stop_audio(void)
{
    cap_stop();
    host_send("{\"type\":\"mic\",\"on\":false}\n");
}

static void tx_begin(long long now)
{
    uint8_t b[DMR_BURST];
    memset(&S.tx, 0, sizeof S.tx);
    S.tx.stream = (uint32_t)rand() ^ (uint32_t)now;
    S.tx.t0 = now;
    S.tx.lc.flco = S.kind == CP_PRIVATE ? DMR_FLCO_PRIVATE : DMR_FLCO_GROUP;
    S.tx.lc.src = S.cp.dmr_id;
    S.tx.lc.dst = S.dmr_id;
    dmr_embedded_lc(&S.tx.lc, S.tx.frag);
    rx_end();
    play_flush();
    dmr_make_lc_burst(b, &S.tx.lc, DMR_DT_VOICE_HEADER, 1);
    tx_send(HB_FT_DATA_SYNC, DMR_DT_VOICE_HEADER, b);
    int tone = !strcmp(S.cp.tx_audio, "tone");
    cap_start(tone);
    if (!tone) host_send("{\"type\":\"mic\",\"on\":true}\n");
    S.ptt = P_KEYING;
    S.tx_t0 = now;
    S.keying_deadline = now + KEYING_MS * 1000LL;
    S.hb_deadline = now + HEARTBEAT_MS * 1000LL;
    set_reason(NULL, NULL);
    logf_("keying: %u to %s%u slot %d", S.cp.dmr_id, S.kind == CP_PRIVATE ? "private " : "TG ", S.dmr_id, S.slot);
}

/* a key released: send what is left, then the terminator */
static void tx_release(void)
{
    if (S.ptt != P_KEYING && S.ptt != P_TX) return;
    if (S.ptt == P_KEYING) {   /* nothing has gone yet but the header */
        tx_stop_audio();
        tx_terminate();
        S.ptt = P_RX;
        S.status_dirty = 1;
        return;
    }
    S.tx.ending = 1;
    tx_stop_audio();
}

static void tx_finish(void)
{
    while (S.tx.qn > 0 && S.tx.qn < 3) memcpy(S.tx.q[S.tx.qn++], dmr_ambe_silence, DMR_AMBE);
    if (S.tx.qn == 3) tx_burst();
    tx_terminate();
    logf_("TX ended: %lu bursts, loudest %d%%", S.tx.bursts, S.tx.peak);
    S.ptt = S.selected ? P_RX : P_IDLE;
    S.tx.ending = 0;
    S.status_dirty = S.form_dirty = 1;
}

static void tx_force_end(const char *code, const char *text)
{
    if (S.ptt != P_KEYING && S.ptt != P_TX) return;
    tx_stop_audio();
    if (S.link == NET_UP) tx_terminate();
    S.ptt = S.selected ? P_RX : P_IDLE;
    S.tx.ending = 0;
    S.need_release = 1;
    set_reason(code, text);
    logf_("TX ended: %s", code);
    S.status_dirty = S.form_dirty = 1;
}

static void tx_tick(long long now)
{
    if (S.ptt != P_KEYING && S.ptt != P_TX) return;
    if (now - S.tx.meter_at >= 100000) { S.tx.meter_at = now; S.status_dirty = 1; }
    if (S.ptt == P_KEYING && now > S.keying_deadline) { tx_force_end("no_ack", "No answer from vocoder"); return; }
    if (!S.tx.ending && now > S.hb_deadline) { tx_force_end("heartbeat_lost", "PTT lost"); return; }
    if (S.ptt == P_TX && now > S.tx_deadline) { tx_force_end("timeout", "Transmit timeout"); return; }
    if (S.tx.ending) {
        if (S.tx.pending <= 0) tx_finish();
        return;
    }
    cap_tick();
    long long due = (now - S.tx.t0) / 20000 + 1;
    while (S.tx.taken < due && S.tx.pending < 6) {
        int16_t pcm[AMBE_SAMPLES];
        cap_frame(pcm);
        if (cap_level() > S.tx.peak) S.tx.peak = cap_level();
        if (cap_peak() > S.tx.meter) S.tx.meter = cap_peak();
        if (ambe_encode(&S.ambe, CH_ENC, pcm) < 0) { tx_force_end("vocoder_missing", "Vocoder missing"); return; }
        S.tx.pending++;
        S.tx.taken++;
    }
}

/* ---------- the vocoder ---------- */

static void on_pcm(void *ctx, int ch, const int16_t *pcm, int n)
{
    (void)ctx;
    if (ch == CH_DEC && S.rx.active && !S.paused) play_push(pcm, n);
}

static void on_bits(void *ctx, int ch, const uint8_t *bits)
{
    (void)ctx;
    if (ch != CH_ENC || (S.ptt != P_KEYING && S.ptt != P_TX)) return;
    S.tx.pending--;
    memcpy(S.tx.q[S.tx.qn++], bits, DMR_AMBE);
    if (S.tx.qn == 3) tx_burst();
}

static void codec_close(long long retry_ms)
{
    if (S.ambe_fd >= 0) close(S.ambe_fd);
    S.ambe_fd = -1;
    S.ambe.fd = -1;
    S.ambe.state = AMBE_CLOSED;
    S.port_next = now_us() + retry_ms * 1000;
    S.status_dirty = S.form_dirty = 1;
}

static void on_ambe_state(void *ctx, enum ambe_state st, const char *why)
{
    (void)ctx;
    logf_("vocoder %s (%s)", ambe_state_name(st), why ? why : "");
    if (st == AMBE_READY) logf_("vocoder %s %s, %d channels", S.ambe.product, S.ambe.version, S.ambe.channels);
    if (st == AMBE_FAILED) {
        if (S.ptt == P_KEYING || S.ptt == P_TX) tx_force_end("vocoder_missing", "Vocoder missing");
        codec_close(3000);
    }
    S.status_dirty = S.form_dirty = 1;
}

static void codec_want(long long now)
{
    if (!S.selected || S.ambe_fd >= 0 || S.port_pending || now < S.port_next) return;
    struct cp_device *d = NULL;
    for (int i = 0; i < S.cp.ndevices; i++) if (!strcmp(S.cp.devices[i].module, "ambe")) d = &S.cp.devices[i];
    if (!d) { S.port_next = now + 3600 * 1000000LL; return; }
    char b[256];
    snprintf(b, sizeof b, "{\"type\":\"port_open\",\"vid\":%u,\"pid\":%u,\"product\":\"%s\"}\n", d->vid, d->pid, d->product);
    host_send(b);
    S.port_pending = 1;
}

/* ---------- selecting and changing ---------- */

static void apply_memory(struct cp_memory *m)
{
    S.memory = m->number;
    S.kind = m->kind;
    S.dmr_id = m->dmr_id;
    S.slot = m->slot == 2 ? 2 : 1;
    S.modified = 0;
    if (m->server[0] && cp_server(&S.cp, m->server) && strcmp(m->server, S.server)) {
        snprintf(S.server, sizeof S.server, "%s", m->server);
        if (S.selected && !S.paused) net_connect();
    }
}

static void select_setup(void)
{
    struct cp_device *dev = cp_device(&S.cp, "dmr-net");
    S.selected = 1;
    S.ptt = P_RX;
    snprintf(S.server, sizeof S.server, "%s", dev && dev->server[0] ? dev->server : S.cp.nservers ? S.cp.servers[0].id : "");
    struct cp_memory *m = cp_memory_number(&S.cp, S.cp.memory);
    if (!m && S.cp.nmemories) m = &S.cp.memories[0];
    if (m) apply_memory(m);
    else { S.memory = 0; S.kind = CP_GROUP; S.dmr_id = 9; S.slot = 2; }
    S.revision++;
    S.port_next = 0;
    if (!S.paused) net_connect();
}

/* A new code plug put in place by someone else: the web setup page writes a
 * new file and renames it over the old one, and the kernel tells us
 * (inotify, IN_MOVED_TO), as it does for one copied in by hand. Nothing is
 * polled. Our own saves land the same way: the file is then the one we last
 * wrote, and is left alone. */
static void codeplug_watch(void)
{
    char dir[512];
    snprintf(dir, sizeof dir, "%s", S.cp_path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else snprintf(dir, sizeof dir, ".");
    S.cp_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (S.cp_watch >= 0 && inotify_add_watch(S.cp_watch, dir, IN_MOVED_TO | IN_CLOSE_WRITE) < 0) {
        close(S.cp_watch);
        S.cp_watch = -1;
    }
    if (S.cp_watch < 0) logf_("cannot watch %s (%s): a new code plug is read when the app starts", dir, strerror(errno));
}

static void codeplug_events(void)
{
    char b[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    const char *name = strrchr(S.cp_path, '/');
    name = name ? name + 1 : S.cp_path;
    ssize_t n;
    while ((n = read(S.cp_watch, b, sizeof b)) > 0)
        for (char *p = b; p < b + n; p += sizeof(struct inotify_event) + ((struct inotify_event *)p)->len) {
            struct inotify_event *ev = (struct inotify_event *)p;
            if (ev->len && !strcmp(ev->name, name)) S.cp_pending = 1;
        }
}

/* read the changed file, never while transmitting. One that does not read
 * changes nothing, and is not tried again until it changes once more. */
static void codeplug_check(void)
{
    struct stat st;
    char err[128], text[48];
    if (!S.cp_pending || S.ptt == P_KEYING || S.ptt == P_TX) return;
    S.cp_pending = 0;
    if (stat(S.cp_path, &st) < 0) return;
    if (st.st_ino == S.cp_st.st_ino && st.st_size == S.cp_st.st_size && st.st_mtime == S.cp_st.st_mtime &&
        st.st_mtim.tv_nsec == S.cp_st.st_mtim.tv_nsec) return;
    S.cp_st = st;
    /* a file that does not load leaves the one in use as it was */
    if (cp_load(&S.cp, S.cp_path, err, sizeof err) < 0) {
        logf_("%s has changed, but %s: keeping the one in use", S.cp_path, err);
        snprintf(text, sizeof text, "Code plug refused: %s", err);
        set_reason("codeplug_invalid", text);
        return;
    }
    logf_("%s has changed: read again", S.cp_path);
    if (S.cp.volume >= 0 && S.cp.volume != S.volume) { S.volume = S.cp.volume; volume_tell(); }
    else S.cp.volume = S.volume;   /* a file without one keeps the level in use */
    if (S.cp.note[0]) { logf_("code plug: %s", S.cp.note); set_reason("codeplug_note", S.cp.note); }
    else set_reason("codeplug_loaded", "Code plug updated");
    if (S.selected) {
        rx_end();
        select_setup();   /* the server, the memory and the contact, from the new file */
    }
    S.form_dirty = S.status_dirty = 1;
}

static int memory_cmp(const void *a, const void *b)
{
    return ((const struct cp_memory *)a)->number - ((const struct cp_memory *)b)->number;
}

/* ---------- requests from the UI ---------- */

static int busy_tx(long long seq)
{
    if (S.ptt == P_KEYING || S.ptt == P_TX) { nak(seq, "transmitting", "Transmitting"); return 1; }
    return 0;
}

static void list_items(long long seq, const char *src, int offset, int count)
{
    struct jw w;
    jw_init(&w, out, sizeof out);
    jw_obj(&w);
    jw_kstr(&w, "type", "items"); jw_kint(&w, "seq", seq); jw_kstr(&w, "source", src); jw_kint(&w, "offset", offset);
    int total = 0;
    jw_key(&w, "items"); jw_arr(&w);
    if (!strcmp(src, "setups")) {
        total = 1;
        if (offset == 0 && count > 0) {
            jw_obj(&w);
            jw_kstr(&w, "device", "dmr-net"); jw_kstr(&w, "mode", "dmr"); jw_kstr(&w, "label", "DMR over IP");
            jw_kbool(&w, "available", 1);
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "modules")) {
        static const char *m[3][3] = {{"mmdvm-net", "MMDVM network", "device"}, {"ambe", "AMBE vocoder", "device"}, {"dmr", "DMR", "mode"}};
        total = 3;
        for (int i = offset; i < 3 && i < offset + count; i++) {
            jw_obj(&w);
            jw_kstr(&w, "name", m[i][0]); jw_kstr(&w, "label", m[i][1]); jw_kstr(&w, "role", m[i][2]);
            jw_kstr(&w, "version", "0.1.0");
            int avail = i != 1 || S.ambe.state == AMBE_READY;
            jw_kbool(&w, "available", avail);
            if (!avail) jw_kstr(&w, "code", "device_lost");
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "servers")) {
        total = S.cp.nservers;
        for (int i = offset; i < total && i < offset + count; i++) {
            struct cp_server *s = &S.cp.servers[i];
            int active = !strcmp(s->id, S.server);
            jw_obj(&w);
            jw_kstr(&w, "id", s->id); jw_kstr(&w, "name", s->name); jw_kstr(&w, "module", s->module);
            jw_kstr(&w, "host", s->host); jw_kint(&w, "port", s->port);
            jw_kbool(&w, "active", active); jw_kbool(&w, "available", 1);
            if (active) {
                jw_kstr(&w, "link", S.link == NET_UP ? "up" : S.link == NET_CONNECTING ? "connecting" : "down");
                if (S.link != NET_UP && S.link_code[0]) {
                    jw_key(&w, "link_reason"); jw_obj(&w); jw_kstr(&w, "code", S.link_code); jw_kstr(&w, "text", S.link_text);
                    jw_obj_end(&w);
                }
            }
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "memories")) {
        struct cp_memory sorted[CP_MEMORIES];
        memcpy(sorted, S.cp.memories, sizeof sorted[0] * (size_t)S.cp.nmemories);
        qsort(sorted, (size_t)S.cp.nmemories, sizeof sorted[0], memory_cmp);
        total = S.cp.nmemories;
        for (int i = offset; i < total && i < offset + count; i++) {
            struct cp_memory *m = &sorted[i];
            char d[64], name[CP_NAME];
            contact_name(m->kind, m->dmr_id, name, sizeof name);
            snprintf(d, sizeof d, "%s %u, slot %d", m->kind == CP_PRIVATE ? "Private" : "TG", m->dmr_id, m->slot);
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name); jw_kstr(&w, "mode", m->mode);
            jw_kstr(&w, "detail", d);
            jw_kbool(&w, "active", m->number == S.memory);
            jw_obj_end(&w);
        }
    } else if (!strcmp(src, "contacts")) {
        /* the talkgroups of the server in use: the contacts its channels use, and those no
         * channel uses, which belong to no one network. The same number on two networks is
         * two contacts (schema/README.md) */
        static int shown[CP_CONTACTS];
        total = 0;
        for (int i = 0; i < S.cp.ncontacts; i++) {
            const char *id = S.cp.contacts[i].id;
            int used = 0, here = 0;
            for (int k = 0; k < S.cp.nmemories; k++) {
                const struct cp_memory *m = &S.cp.memories[k];
                if (strcmp(m->contact, id)) continue;
                used = 1;
                if (!m->server[0] || !strcmp(m->server, S.server)) here = 1;
            }
            if (here || !used) shown[total++] = i;
        }
        for (int i = offset; i < total && i < offset + count; i++) {
            struct cp_contact *c = &S.cp.contacts[shown[i]];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name);
            jw_key(&w, "dmr"); jw_obj(&w);
            jw_kstr(&w, "kind", c->kind == CP_PRIVATE ? "private" : "group"); jw_kint(&w, "dmr_id", c->dmr_id);
            jw_obj_end(&w);
            jw_obj_end(&w);
        }
    } else {
        nak(seq, "not_found", "No such list");
        return;
    }
    jw_arr_end(&w);
    jw_kint(&w, "total", total);
    jw_obj_end(&w);
    send_line(&S.ui, &w);
}

static void ptt_request(const char *state, long long now)
{
    if (!strcmp(state, "up")) {
        S.need_release = 0;
        tx_release();
        return;
    }
    if (!strcmp(state, "hold")) {
        if (S.ptt == P_KEYING || S.ptt == P_TX) S.hb_deadline = now + HEARTBEAT_MS * 1000LL;
        return;
    }
    if (strcmp(state, "down")) return;
    if (S.ptt == P_KEYING || S.ptt == P_TX) { S.hb_deadline = now + HEARTBEAT_MS * 1000LL; return; }
    const char *text, *code = tx_refusal(&text);
    if (!code && S.paused) { code = "session_ended"; text = "Radio paused"; }
    if (code) { set_reason(code, text); logf_("PTT refused: %s", code); return; }
    tx_begin(now);
}

static int read_contact(const char *v, const char *e, int *kind, uint32_t *id)
{
    double d;
    char k[16];
    if (t48_json_num(v, e, &d)) { *kind = CP_GROUP; *id = (uint32_t)d; return 1; }
    long long n;
    if (!jr_int(v, e, "dmr_id", &n)) return 0;
    *id = (uint32_t)n;
    *kind = jr_str(v, e, "kind", k, sizeof k) && !strcmp(k, "private") ? CP_PRIVATE : CP_GROUP;
    return 1;
}

static void ui_message(char *line, size_t len)
{
    const char *e = line + len;
    char type[24];
    long long seq = jr_int_or(line, e, "seq", 0);
    long long now = now_us();
    if (!jr_str(line, e, "type", type, sizeof type)) return;

    if (!strcmp(type, "hello")) {
        int ok = 0;
        for (const char *v = t48_json_first(t48_json_get(line, e, "versions"), e); v; v = t48_json_next(v, e)) {
            double d;
            if (t48_json_num(v, e, &d) && (int)d == PROTO_VERSION) ok = 1;
        }
        if (!ok) { nak(seq, "unsupported_version", "Update needed"); return; }
        struct jw w;
        jw_init(&w, out, sizeof out);
        jw_obj(&w); jw_kstr(&w, "type", "hello"); jw_kint(&w, "seq", seq); jw_kint(&w, "version", PROTO_VERSION); jw_obj_end(&w);
        send_line(&S.ui, &w);
        S.ui_hello = 1;
        send_state();
        return;
    }
    if (!S.ui_hello) { nak(seq, "unsupported", "Say hello first"); return; }

    if (!strcmp(type, "list")) {
        char src[24] = "";
        jr_str(line, e, "source", src, sizeof src);
        list_items(seq, src, (int)jr_int_or(line, e, "offset", 0), (int)jr_int_or(line, e, "count", 20));
    } else if (!strcmp(type, "select")) {
        char dev[CP_ID] = "", mode[16] = "";
        jr_str(line, e, "device", dev, sizeof dev);
        jr_str(line, e, "mode", mode, sizeof mode);
        if (busy_tx(seq)) return;
        if (strcmp(dev, "dmr-net") || strcmp(mode, "dmr")) { nak(seq, "not_found", "No such setup"); return; }
        ack(seq);
        if (!S.selected) select_setup();
        send_state();
    } else if (!strcmp(type, "recall")) {
        if (busy_tx(seq)) return;
        struct cp_memory *m = cp_memory_number(&S.cp, (int)jr_int_or(line, e, "number", -1));
        if (!m || strcmp(m->mode, "dmr")) { nak(seq, "not_found", "No such memory"); return; }
        ack(seq);
        apply_memory(m);
        S.cp.memory = m->number;
        save_codeplug();
        S.revision++;
        send_form();
    } else if (!strcmp(type, "step")) {
        if (busy_tx(seq)) return;
        int delta = (int)jr_int_or(line, e, "delta", 1);
        if (!S.cp.nmemories) { nak(seq, "not_found", "No memories"); return; }
        struct cp_memory sorted[CP_MEMORIES];
        memcpy(sorted, S.cp.memories, sizeof sorted[0] * (size_t)S.cp.nmemories);
        qsort(sorted, (size_t)S.cp.nmemories, sizeof sorted[0], memory_cmp);
        int at = 0;
        for (int i = 0; i < S.cp.nmemories; i++) if (sorted[i].number == S.memory) at = i;
        at = ((at + delta) % S.cp.nmemories + S.cp.nmemories) % S.cp.nmemories;
        ack(seq);
        apply_memory(cp_memory_number(&S.cp, sorted[at].number));
        S.cp.memory = S.memory;
        save_codeplug();
        S.revision++;
        send_form();
    } else if (!strcmp(type, "vfo")) {
        nak(seq, "unsupported", "No VFO for a network");
    } else if (!strcmp(type, "set")) {
        char field[24] = "";
        jr_str(line, e, "field", field, sizeof field);
        const char *v = t48_json_get(line, e, "value");
        if (busy_tx(seq)) return;
        if (jr_int_or(line, e, "revision", -1) != S.revision) { nak(seq, "stale_revision", "Settings have changed"); return; }
        if (!strcmp(field, "server")) {
            char id[CP_ID];
            struct cp_server *s;
            if (!t48_json_str(v, e, id, sizeof id) || !(s = cp_server(&S.cp, id))) { nak(seq, "not_found", "No such server"); return; }
            ack(seq);
            snprintf(S.server, sizeof S.server, "%s", id);
            struct cp_device *dev = cp_device(&S.cp, "dmr-net");
            if (dev) { snprintf(dev->server, sizeof dev->server, "%s", id); save_codeplug(); }
            struct cp_memory *m = cp_memory_number(&S.cp, S.memory);
            if (m && m->server[0] && strcmp(m->server, id)) S.modified = 1;
            if (!S.paused) net_connect();
        } else if (!strcmp(field, "contact")) {
            int kind;
            uint32_t id;
            if (!read_contact(v, e, &kind, &id) || id < 1 || id > 16777215) { nak(seq, "invalid_value", "1 to 16777215"); return; }
            ack(seq);
            S.kind = kind; S.dmr_id = id; S.modified = 1;
        } else if (!strcmp(field, "slot")) {
            double d;
            if (!t48_json_num(v, e, &d) || (d != 1 && d != 2)) { nak(seq, "invalid_value", "Slot 1 or 2"); return; }
            ack(seq);
            S.slot = (int)d; S.modified = 1;
        } else {
            nak(seq, "not_found", "No such field");
            return;
        }
        S.revision++;
        send_form();
    } else if (!strcmp(type, "save")) {
        if (busy_tx(seq)) return;
        if (jr_int_or(line, e, "revision", -1) != S.revision) { nak(seq, "stale_revision", "Settings have changed"); return; }
        long long number = jr_int_or(line, e, "number", 0);
        struct cp_memory *m = number ? cp_memory_number(&S.cp, (int)number) : cp_memory_number(&S.cp, S.memory);
        if (number && (m || cp_number_taken(&S.cp, (int)number))) { nak(seq, "invalid_value", "That memory number is taken"); return; }
        if (!m) {
            if (S.cp.nmemories >= CP_MEMORIES || number < 1) { nak(seq, "invalid_value", "No room"); return; }
            m = &S.cp.memories[S.cp.nmemories++];
            memset(m, 0, sizeof *m);
            m->number = (int)number;
            cp_new_channel_id(&S.cp, (int)number, m->id, sizeof m->id);
            snprintf(m->mode, sizeof m->mode, "dmr");
            if (!jr_str(line, e, "name", m->name, sizeof m->name)) snprintf(m->name, sizeof m->name, "Memory %lld", number);
        }
        ack(seq);
        m->kind = S.kind; m->dmr_id = S.dmr_id; m->slot = S.slot;
        S.memory = m->number; S.modified = 0; S.cp.memory = m->number;
        save_codeplug();
        S.revision++;
        send_form();
    } else if (!strcmp(type, "ptt")) {
        char st[8] = "";
        jr_str(line, e, "state", st, sizeof st);
        if (strcmp(st, "hold")) ack(seq);   /* a hold is a report: not answered */
        ptt_request(st, now);
    } else if (!strcmp(type, "tx_enable")) {
        ack(seq);
        S.tx_enabled = jr_bool_or(line, e, "enabled", 0);
        if (!S.tx_enabled) tx_force_end("tx_disabled", "TX disabled");
        S.status_dirty = S.form_dirty = 1;
    } else if (!strcmp(type, "audio")) {
        char r[16];
        long long v;
        ack(seq);
        if (jr_str(line, e, "route", r, sizeof r))
            for (int i = 0; i < 3; i++)
                if (!strcmp(r, route_names[i]) && S.route != i) {
                    char b[64];
                    S.route = i;
                    snprintf(b, sizeof b, "{\"type\":\"route\",\"route\":\"%s\"}\n", r);
                    host_send(b);
                }
        if (jr_int(line, e, "volume", &v)) {
            S.volume = v < 0 ? 0 : v > 15 ? 15 : (int)v;
            S.cp.volume = S.volume;
            S.volume_save = now_us() + VOLUME_SAVE_US;
            volume_tell();
        }
        S.status_dirty = 1;
    } else if (!strcmp(type, "function")) {
        char id[24] = "", st[8] = "";
        jr_str(line, e, "id", id, sizeof id);
        jr_str(line, e, "state", st, sizeof st);
        if (strcmp(id, "reconnect")) { nak(seq, "not_found", "No such function"); return; }
        if (busy_tx(seq)) return;
        ack(seq);
        if (!strcmp(st, "down") && S.selected && !S.paused) net_connect();
    } else if (!strcmp(type, "key")) {
        ack(seq);   /* nothing is sent on keys during TX in DMR yet */
    } else {
        nak(seq, "unsupported", "Not supported");
    }
}

static void host_message(char *line, size_t len)
{
    const char *e = line + len;
    char type[24];
    if (!jr_str(line, e, "type", type, sizeof type)) return;
    if (!strcmp(type, "port")) {
        int fd = ipc_take_fd(&S.host);
        S.port_pending = 0;
        if (jr_bool_or(line, e, "ok", 0) && fd >= 0) {
            S.ambe_fd = fd;
            ambe_start(&S.ambe, fd);
            logf_("vocoder port open");
        } else {
            if (fd >= 0) close(fd);
            S.port_next = now_us() + 5000000;
        }
        S.status_dirty = 1;
    } else if (!strcmp(type, "ports_changed")) {
        S.port_next = 0;
    } else if (!strcmp(type, "pause")) {
        tx_force_end("session_ended", "Radio paused");
        rx_end();
        play_flush();
        net_stop(&S.net);
        S.paused = 1;
        host_send("{\"type\":\"paused\"}\n");
    } else if (!strcmp(type, "resume")) {
        S.paused = 0;
        if (S.selected) net_connect();
        S.status_dirty = 1;
    }
}

/* ---------- the loop ---------- */

int svc_main(int ui_fd, int host_fd, const char *codeplug_path)
{
    memset(&S, 0, sizeof S);
    ipc_init(&S.ui, ui_fd);
    ipc_init(&S.host, host_fd);
    snprintf(S.cp_path, sizeof S.cp_path, "%s", codeplug_path);
    codeplug_start();
    cp_remember();
    codeplug_watch();
    srand((unsigned)now_us());
    S.ambe_fd = -1;
    S.ambe.fd = -1;
    S.ambe.on_pcm = on_pcm;
    S.ambe.on_bits = on_bits;
    S.ambe.on_state = on_ambe_state;
    net_init(&S.net);
    S.net.on_link = on_link;
    S.net.on_dmrd = on_dmrd;
    S.volume = S.cp.volume >= 0 ? S.cp.volume : VOLUME_DEFAULT;
    play_open();
    volume_tell();

    for (;;) {
        struct pollfd p[5];
        int n = 0, ni = -1, ai = -1, wi = -1;
        p[n++] = (struct pollfd){S.ui.fd, POLLIN, 0};
        p[n++] = (struct pollfd){S.host.fd, POLLIN, 0};
        if (net_fd(&S.net) >= 0) { ni = n; p[n++] = (struct pollfd){net_fd(&S.net), POLLIN, 0}; }
        if (S.ambe_fd >= 0) { ai = n; p[n++] = (struct pollfd){S.ambe_fd, POLLIN, 0}; }
        if (S.cp_watch >= 0) { wi = n; p[n++] = (struct pollfd){S.cp_watch, POLLIN, 0}; }
        int busy = S.ptt == P_KEYING || S.ptt == P_TX || S.rx.active || play_active();
        poll(p, (nfds_t)n, busy ? 5 : 100);
        long long now = now_us();

        if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (ipc_read(&S.ui) < 0) break;
            size_t len;
            char *line;
            while ((line = ipc_next(&S.ui, &len))) ui_message(line, len);
        }
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (ipc_read(&S.host) < 0) break;
            size_t len;
            char *line;
            while ((line = ipc_next(&S.host, &len))) host_message(line, len);
        }
        if (ni >= 0 && (p[ni].revents & (POLLIN | POLLERR))) net_read(&S.net, now);
        if (ai >= 0 && (p[ai].revents & (POLLIN | POLLHUP | POLLERR)) && S.ambe_fd >= 0) {
            if (ambe_read(&S.ambe, now) < 0 && S.ambe_fd >= 0) codec_close(1000);
        }
        net_tick(&S.net, now);
        if (S.ambe_fd >= 0) ambe_tick(&S.ambe, now);
        codec_want(now);
        tx_tick(now);
        if (wi >= 0 && (p[wi].revents & POLLIN)) codeplug_events();
        codeplug_check();
        if (S.volume_save && now >= S.volume_save && S.ptt != P_KEYING && S.ptt != P_TX) {
            S.volume_save = 0;
            save_codeplug();
        }
        if (S.rx.active && now - S.rx.last > CALL_GAP_MS * 1000LL) rx_end();
        play_tick();
        if (S.form_dirty) send_form();
        if (S.status_dirty) send_status();
    }
    tx_force_end("session_ended", "Radio closed");
    net_stop(&S.net);
    if (S.ambe_fd >= 0) close(S.ambe_fd);
    if (S.cp_watch >= 0) close(S.cp_watch);
    logf_("service stopped");
    return 0;
}
