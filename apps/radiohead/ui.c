// SPDX-License-Identifier: AGPL-3.0-or-later
/* ui: the RadioHead app's screens. See ui.h.
 *
 * Everything shown comes from the service: state, form, status and call
 * messages. Keys and touches become requests. The only things kept here are
 * the call list (last heard), the lists last asked for, and the TX setting,
 * which the app remembers in its data folder and sends after each hello.
 *
 * Keys: Mute is PTT, held to talk; while it is held a heartbeat goes every
 * 200 ms from this loop, so a stuck UI stops TX. Lifting the handset moves the
 * sound to it, putting it down moves it back to the loudspeaker; Speaker and
 * Headset choose those. Up and down step through memories, digits and # (or
 * OK) choose one by number, OK while a call is heard replies to it.
 *
 * DMR, M17 and EchoLink share the screens. What differs is read from the form:
 * DMR's talkgroup and slot, M17's destination callsign, reflector module and
 * CAN, EchoLink's and AllStarLink's node. In those two the talkgroup key opens
 * the nodes in the contacts; choosing one connects to it.
 * In M17 the talkgroup key opens the reflector modules instead: a module is
 * chosen from the list, by stepping with left and right, or typed as on a
 * phone (2 is A, again B, again C), and the service connects again on it.
 * Like a talkgroup typed in DMR, it is a change to the memory until saved
 * (Menu, Save to memory). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>
#include "ipc.h"
#include "jw.h"
#include "sdr.h"
#include "ui.h"

#define T_CLOCK 0                  /* timers */
#define T_HEARTBEAT 1
#define T_TOAST 2
#define T_DRAW 3                   /* draws are put together: one picture for a burst of messages */
#define T_SDR 4                    /* an SDR receiver: new spectrum rows, a tuning key held */
#define HEARTBEAT_MS 200
#define CALLS 50
#define LISTMAX 100
#define VOLUME_MAX 15        /* the phone's own volume steps (T48_VOLUME_MAX) */

enum screen { SC_MAIN, SC_SERVERS, SC_MEMORIES, SC_LASTHEARD, SC_TALKGROUP, SC_MENU, SC_SETUPS, SC_MODULE, SC_WATERFALL, SC_BANDS, SC_FREQ, SC_ZONES };
enum action { A_NONE, A_MEMORY, A_MODE, A_TALKGROUP, A_LASTHEARD, A_MENU, A_REPLY, A_BACK, A_USE, A_SET, A_KIND, A_MODULE, A_CONTACT,
              A_CLEAR, A_SERVERS, A_WATERFALL, A_REFRESH, A_RF_ZONE, A_ADD_CONTACT, A_ZONE, A_ZONES, A_ROW };
/* an SDR receiver's own, apart from the rows' numbers */
enum { A_SDR = 100000, A_SDR_SAVE, A_SDR_FREQ };

struct call {
    int id, active;
    char source[40], source_detail[40], destination[40], summary[64], detail[2][24];
    char reply_kind[10];
    unsigned reply_id;
    char reply_call[16];           /* M17, EchoLink */
    int reply_slot;
    /* who called, for Add contact: the mode, the DMR id or the callsign, a name, and whether they are a contact */
    char caller_mode[12], caller_call[16], caller_name[40];
    unsigned caller_id;
    int caller_contact;
    long long start_ms, end_ms;
    char hhmm[8];
};

struct row { char title[48], sub[64], right[48]; int lamp; int value; char id[24], mode[12]; };

static struct {
    struct ipc svc;
    t48_surface *s;
    int big;                       /* the T48S layout */
    char conf[512];
    int seq;
    /* from the service */
    int hello, selected, tx_enabled;
    int revision, mem_number, modified, has_memory;
    char mem_name[40];
    char server_id[24], server_name[40];
    char mode[12];                 /* "dmr", "ysf", "m17", "echolink" or "allstar" */
    char kind[10], contact_label[24], contact_name[40];
    unsigned dmr_id;
    int slot;
    char callsign[16];             /* M17: the destination, the module, the CAN; EchoLink: the node */
    char module[4];
    char modules[32];              /* the modules the form offers, "AB...Z" */
    int last_digit;                /* the module screen: the key typed last, to step through its letters */
    int can;
    int dg_id;                     /* YSF */
    int tx_allowed;
    char tx_code[24], tx_text[48];
    char ptt[8], link[12], link_code[24], link_text[48], reason[24], reason_text[48];
    char route[10], vocoder[10];
    int volume, tx_timeout;
    int tx_db, tx_db_hold;         /* the level going out, and its recent peak */
    long long tx_db_hold_ms;
    long long tx_start_ms;
    char zone[40];                 /* the memories' zone, "" for every channel, when the code plug has zones */
    int zones;
    int zones_back;                /* the screen the Zones list goes back to */
    struct call calls[CALLS];      /* newest first */
    int ncalls;
    long long since_ms;
    /* the screen */
    enum screen sc;
    int sel;
    struct row rows[LISTMAX];
    int nrows;
    char entry[12];                /* digits being typed */
    int entry_private;
    char toast[64];
    int ptt_held;
    int flipping, draw_pending, lamps;
    struct { int x, y, w, h, act; } hits[16];
    int nhits;
    /* an SDR receiver (lib/sdr): the tuner as the service says, the store it fills, the waterfall drawn from it */
    sdr_tuner t;
    int has_spectrum;
    int sig_have, sig_power, sig_noise;
    sdr_spectrum *sp;
    sdr_waterfall *wf;
    int sp_asked, sp_seen;
    int dragging, drag_x, drag_moved;
    long long drag_center;
    int hold_key, hold_n;
    long long hold_next;
    t48_kbd kbd;
    int soft_page;
    /* a RadioFoundry radiohead: what its view says, from the service's status */
    struct {
        int have, zone, zones, position, size, vfo, squelch, monitor, rssi, battery, target_private;
        unsigned target, dmr_id;
        long long rx_hz, tx_hz;
        char board[32], version[48], state[12], mode[8], zone_name[32], channel[32], power[16], target_name[32];
    } rf;
} U;

static const t48_theme *th(void) { return t48_theme_now(); }

/* ---------- talking to the service ---------- */

static void send_obj(struct jw *w)
{
    int n = jw_line(w);
    if (n > 0) ipc_send(&U.svc, w->b, (size_t)n, -1);
}

#define REQ(type) char b_[512]; struct jw w_; jw_init(&w_, b_, sizeof b_); jw_obj(&w_); jw_kstr(&w_, "type", type); jw_kint(&w_, "seq", ++U.seq)
#define SEND() do { jw_obj_end(&w_); send_obj(&w_); } while (0)

static void req_list_refresh(const char *src) { REQ("list"); jw_kstr(&w_, "source", src); jw_kint(&w_, "offset", 0); jw_kint(&w_, "count", LISTMAX); jw_kbool(&w_, "refresh", 1); SEND(); }
static void req_list_from(const char *src, int offset) { REQ("list"); jw_kstr(&w_, "source", src); jw_kint(&w_, "offset", offset); jw_kint(&w_, "count", LISTMAX - offset); SEND(); }
static void req_list(const char *src) { REQ("list"); jw_kstr(&w_, "source", src); jw_kint(&w_, "offset", 0); jw_kint(&w_, "count", LISTMAX); SEND(); }
static void req_ptt(const char *st) { REQ("ptt"); jw_kstr(&w_, "state", st); SEND(); }
static void req_recall(int n) { REQ("recall"); jw_kint(&w_, "number", n); SEND(); }
static void req_step(int d) { REQ("step"); jw_kint(&w_, "delta", d); SEND(); }
/* the memories' next zone, or the one before, and the list again */
static const char *mode_word(const char *mode);
static void req_zone(int d) { REQ("zone"); jw_kint(&w_, "delta", d); SEND(); U.sel = 0; req_list("memories"); }
/* from the main screen: the next zone or the one before, and onto one of its channels */
/* one zone, picked from the Zones list: -1 for every channel */
static void req_zone_to(int index) { REQ("zone"); jw_kint(&w_, "index", index); SEND(); }
static void req_zone_select(int d) { REQ("zone"); jw_kint(&w_, "delta", d); jw_kbool(&w_, "select", 1); SEND(); }
static void req_tx_enable(int on) { REQ("tx_enable"); jw_kbool(&w_, "enabled", on); SEND(); }
static void req_route(const char *r) { REQ("audio"); jw_kstr(&w_, "route", r); SEND(); }
static void req_volume(int v) { REQ("audio"); jw_kint(&w_, "volume", v); SEND(); }
static void req_function(const char *id) { REQ("function"); jw_kstr(&w_, "id", id); jw_kstr(&w_, "state", "down"); SEND(); }
static void req_set_server(const char *id) { REQ("set"); jw_kint(&w_, "revision", U.revision); jw_kstr(&w_, "field", "server"); jw_kstr(&w_, "value", id); SEND(); }
static void req_select(const char *dev, const char *mode) { REQ("select"); jw_kstr(&w_, "device", dev); jw_kstr(&w_, "mode", mode); SEND(); }
static void req_set_callsign(const char *call)
{
    REQ("set");
    jw_kint(&w_, "revision", U.revision); jw_kstr(&w_, "field", "contact");
    jw_key(&w_, "value"); jw_obj(&w_); jw_kstr(&w_, "callsign", call); jw_obj_end(&w_);
    SEND();
}
static int m17(void) { return !strcmp(U.mode, "m17"); }
static int ysf(void) { return !strcmp(U.mode, "ysf"); }
static int ds(void) { return !strcmp(U.mode, "dstar"); }
static int sdr(void) { return !strcmp(U.mode, "sdr"); }
static int el(void) { return !strcmp(U.mode, "echolink"); }
static int as(void) { return !strcmp(U.mode, "allstar"); }
static int rf(void) { return !strcmp(U.mode, "rfoundry"); }
static int rf_dmr(void) { return rf() && !strcmp(U.rf.mode, "dmr"); }
static void req_set_num(const char *field, long long v) { REQ("set"); jw_kint(&w_, "revision", U.revision); jw_kstr(&w_, "field", field); jw_kint(&w_, "value", v); SEND(); }
static void req_set_bool(const char *field, int v) { REQ("set"); jw_kint(&w_, "revision", U.revision); jw_kstr(&w_, "field", field); jw_kbool(&w_, "value", v); SEND(); }
static int node_mode(void) { return el() || as(); }     /* a node, connected to: EchoLink, AllStarLink */
static int by_call(void) { return m17() || node_mode(); }   /* a destination chosen from callsign contacts */
static void req_set_module(const char *mod) { REQ("set"); jw_kint(&w_, "revision", U.revision); jw_kstr(&w_, "field", "module"); jw_kstr(&w_, "value", mod); SEND(); }
static void req_save(void) { REQ("save"); jw_kint(&w_, "revision", U.revision); SEND(); }
/* an SDR receiver's tuner: one change, as lib/sdr's rules make it */
static void req_tune_ll(const char *k, long long v) { REQ("tune"); jw_kint(&w_, k, v); SEND(); }
static void req_tune_str(const char *k, const char *v) { REQ("tune"); jw_kstr(&w_, k, v); SEND(); }
static void req_zoom(double f) { char b_[128]; snprintf(b_, sizeof b_, "{\"type\":\"tune\",\"seq\":%d,\"zoom\":%g}\n", ++U.seq, f); ipc_send(&U.svc, b_, strlen(b_), -1); }
static void req_pan(int dx, int width, long long from) { REQ("tune"); jw_kint(&w_, "pan_px", dx); jw_kint(&w_, "width", width); jw_kint(&w_, "from", from); SEND(); }
static void req_save_new(void) { REQ("save"); jw_kint(&w_, "revision", U.revision); jw_kint(&w_, "number", -1); SEND(); }
static void req_set_contact(const char *kind, unsigned id, int slot)
{
    {
        REQ("set");
        jw_kint(&w_, "revision", U.revision); jw_kstr(&w_, "field", "contact");
        jw_key(&w_, "value"); jw_obj(&w_); jw_kstr(&w_, "kind", kind); jw_kint(&w_, "dmr_id", id); jw_obj_end(&w_);
        SEND();
    }
    if (slot && slot != U.slot) {
        /* the second set quotes the revision the first will make */
        REQ("set");
        jw_kint(&w_, "revision", U.revision + 1); jw_kstr(&w_, "field", "slot"); jw_kint(&w_, "value", slot);
        SEND();
    }
}

static void save_conf(void)
{
    FILE *f = fopen(U.conf, "w");
    if (!f) return;
    fprintf(f, "tx_enabled=%d\n", U.tx_enabled);
    fclose(f);
}

static int load_conf_tx(void)
{
    FILE *f = fopen(U.conf, "r");
    int v = 1;
    if (!f) return v;
    char line[64];
    while (fgets(line, sizeof line, f)) sscanf(line, "tx_enabled=%d", &v);
    fclose(f);
    return v;
}

static void toast(const char *text)
{
    snprintf(U.toast, sizeof U.toast, "%s", text);
    t48_timer(T_TOAST, 3000, 0);
}

/* ---------- reading what the service says ---------- */

static void read_form(const char *f, const char *e)
{
    U.revision = (int)jr_int_or(f, e, "revision", U.revision);
    const char *m = t48_json_get(f, e, "memory");
    U.has_memory = m && !jr_is_null(m, e);
    if (U.has_memory) {
        U.mem_number = (int)jr_int_or(m, e, "number", 0);
        jr_str(m, e, "name", U.mem_name, sizeof U.mem_name);
        U.modified = jr_bool_or(m, e, "modified", 0);
    }
    if (!rf()) {
        U.zones = (int)jr_int_or(f, e, "zones", 0);
        U.zone[0] = 0;
        jr_str(f, e, "zone", U.zone, sizeof U.zone);
    }
    U.contact_name[0] = 0;   /* a form without a destination (YSF) leaves none, not the last mode's */
    for (const char *v = t48_json_first(t48_json_get(f, e, "fields"), e); v; v = t48_json_next(v, e)) {
        char id[24] = "";
        jr_str(v, e, "id", id, sizeof id);
        if (!strcmp(id, "server")) {
            jr_str(v, e, "value", U.server_id, sizeof U.server_id);
            if (!jr_str(v, e, "value_label", U.server_name, sizeof U.server_name)) snprintf(U.server_name, sizeof U.server_name, "%s", U.server_id);
        } else if (!strcmp(id, "contact")) {
            const char *val = t48_json_get(v, e, "value");
            jr_str(v, e, "label", U.contact_label, sizeof U.contact_label);
            jr_str(val, e, "kind", U.kind, sizeof U.kind);
            jr_str(val, e, "name", U.contact_name, sizeof U.contact_name);
            U.dmr_id = (unsigned)jr_int_or(val, e, "dmr_id", 0);
            jr_str(val, e, "callsign", U.callsign, sizeof U.callsign);
        } else if (!strcmp(id, "slot")) {
            U.slot = (int)jr_int_or(v, e, "value", 1);
        } else if (!strcmp(id, "module")) {
            jr_str(v, e, "value", U.module, sizeof U.module);
            int n = 0;
            for (const char *o = t48_json_first(t48_json_get(v, e, "options"), e); o && n < (int)sizeof U.modules - 1; o = t48_json_next(o, e)) {
                char c[4] = "";
                if (t48_json_str(o, e, c, sizeof c) && c[0]) U.modules[n++] = c[0];
            }
            U.modules[n] = 0;
        } else if (!strcmp(id, "can")) {
            U.can = (int)jr_int_or(v, e, "value", 0);
        } else if (!strcmp(id, "dg_id")) {
            U.dg_id = (int)jr_int_or(v, e, "value", 0);
        }
    }
    U.has_spectrum = jr_bool_or(t48_json_get(f, e, "capabilities"), e, "spectrum", 0);
    const char *tx = t48_json_get(f, e, "tx");
    U.tx_allowed = jr_bool_or(tx, e, "allowed", 0);
    U.tx_code[0] = U.tx_text[0] = 0;
    jr_str(tx, e, "code", U.tx_code, sizeof U.tx_code);
    jr_str(tx, e, "text", U.tx_text, sizeof U.tx_text);
}

static void read_status(const char *st, const char *e)
{
    char was[8], reason_was[24];
    snprintf(was, sizeof was, "%s", U.ptt);
    snprintf(reason_was, sizeof reason_was, "%s", U.reason);
    jr_str(st, e, "ptt", U.ptt, sizeof U.ptt);
    jr_str(st, e, "link", U.link, sizeof U.link);
    const char *lr = t48_json_get(st, e, "link_reason");
    U.link_code[0] = U.link_text[0] = 0;
    jr_str(lr, e, "code", U.link_code, sizeof U.link_code);
    jr_str(lr, e, "text", U.link_text, sizeof U.link_text);
    const char *r = t48_json_get(st, e, "reason");
    U.reason[0] = U.reason_text[0] = 0;
    jr_str(r, e, "code", U.reason, sizeof U.reason);
    jr_str(r, e, "text", U.reason_text, sizeof U.reason_text);
    const char *a = t48_json_get(st, e, "audio");
    jr_str(a, e, "route", U.route, sizeof U.route);
    U.volume = (int)jr_int_or(a, e, "volume", U.volume);
    jr_str(st, e, "vocoder", U.vocoder, sizeof U.vocoder);
    U.tx_timeout = (int)jr_int_or(st, e, "tx_timeout", 180);
    const char *sig = t48_json_get(st, e, "signal");
    U.sig_have = sig != NULL;
    U.sig_power = (int)jr_int_or(sig, e, "power_db", 0);
    U.sig_noise = (int)jr_int_or(sig, e, "noise_db", 0);
    U.tx_db = (int)jr_int_or(st, e, "tx_level_db", -90);
    const char *rr = t48_json_get(st, e, "radio");
    U.rf.have = rr && jr_bool_or(rr, e, "have", 0);
    if (rr) {
        jr_str(rr, e, "board", U.rf.board, sizeof U.rf.board);
        jr_str(rr, e, "version", U.rf.version, sizeof U.rf.version);
        jr_str(rr, e, "state", U.rf.state, sizeof U.rf.state);
        jr_str(rr, e, "mode", U.rf.mode, sizeof U.rf.mode);
        jr_str(rr, e, "zone_name", U.rf.zone_name, sizeof U.rf.zone_name);
        jr_str(rr, e, "channel", U.rf.channel, sizeof U.rf.channel);
        jr_str(rr, e, "power", U.rf.power, sizeof U.rf.power);
        U.rf.target_name[0] = 0;
        jr_str(rr, e, "target_name", U.rf.target_name, sizeof U.rf.target_name);
        U.rf.dmr_id = (unsigned)jr_int_or(rr, e, "dmr_id", 0);
        U.rf.zone = (int)jr_int_or(rr, e, "zone", 1); U.rf.zones = (int)jr_int_or(rr, e, "zones", 1);
        U.rf.position = (int)jr_int_or(rr, e, "position", 1); U.rf.size = (int)jr_int_or(rr, e, "size", 0);
        U.rf.vfo = jr_bool_or(rr, e, "vfo", 0); U.rf.monitor = jr_bool_or(rr, e, "monitor", 0);
        U.rf.rx_hz = jr_int_or(rr, e, "rx_hz", 0); U.rf.tx_hz = jr_int_or(rr, e, "tx_hz", 0);
        U.rf.squelch = (int)jr_int_or(rr, e, "squelch", 0); U.rf.rssi = (int)jr_int_or(rr, e, "rssi_dbm", -140);
        U.rf.battery = (int)jr_int_or(rr, e, "battery", -1);
        U.rf.target = (unsigned)jr_int_or(rr, e, "target", 0); U.rf.target_private = jr_bool_or(rr, e, "target_private", 0);
    }
    if (U.tx_db >= U.tx_db_hold || t48_now_ms() - U.tx_db_hold_ms > 1500) { U.tx_db_hold = U.tx_db; U.tx_db_hold_ms = t48_now_ms(); }
    int tx = !strcmp(U.ptt, "tx") || !strcmp(U.ptt, "keying");
    if (tx && strcmp(was, "tx") && strcmp(was, "keying")) U.tx_start_ms = t48_now_ms() - jr_int_or(st, e, "tx_ms", 0);
    if (!strcmp(U.ptt, "tx") && strcmp(was, "tx")) U.tx_start_ms = t48_now_ms() - jr_int_or(st, e, "tx_ms", 0);
    if (U.reason[0] && strcmp(U.reason, reason_was)) toast(U.reason_text);
}

static struct call *call_by_id(int id)
{
    for (int i = 0; i < U.ncalls; i++) if (U.calls[i].id == id) return &U.calls[i];
    if (U.ncalls == CALLS) U.ncalls--;
    memmove(&U.calls[1], &U.calls[0], sizeof U.calls[0] * (size_t)U.ncalls);
    U.ncalls++;
    memset(&U.calls[0], 0, sizeof U.calls[0]);
    U.calls[0].id = id;
    return &U.calls[0];
}

static void read_call(const char *c, const char *e)
{
    char state[8] = "";
    jr_str(c, e, "state", state, sizeof state);
    int id = (int)jr_int_or(c, e, "id", 0);
    long long ms = jr_int_or(c, e, "ms", 0), now = t48_now_ms();
    int fresh = 0;
    for (int i = 0; i < U.ncalls; i++) if (U.calls[i].id == id) fresh = 1;
    struct call *k = call_by_id(id);
    if (!fresh) {
        k->start_ms = now - ms;
        time_t t = time(NULL) - ms / 1000;
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(k->hhmm, sizeof k->hhmm, "%H:%M", &tm);
    }
    int nd = 0;
    for (const char *v = t48_json_first(t48_json_get(c, e, "items"), e); v; v = t48_json_next(v, e)) {
        char role[24] = "", val[64] = "";
        jr_str(v, e, "role", role, sizeof role);
        jr_str(v, e, "value", val, sizeof val);
        if (!strcmp(role, "source")) snprintf(k->source, sizeof k->source, "%s", val);
        else if (!strcmp(role, "source_detail")) snprintf(k->source_detail, sizeof k->source_detail, "%s", val);
        else if (!strcmp(role, "destination")) snprintf(k->destination, sizeof k->destination, "%s", val);
        else if (!strcmp(role, "summary")) snprintf(k->summary, sizeof k->summary, "%s", val);
        else if (!strcmp(role, "detail") && nd < 2) snprintf(k->detail[nd++], sizeof k->detail[0], "%s", val);
    }
    const char *r = t48_json_get(c, e, "reply");
    jr_str(t48_json_get(r, e, "contact"), e, "kind", k->reply_kind, sizeof k->reply_kind);
    k->reply_id = (unsigned)jr_int_or(t48_json_get(r, e, "contact"), e, "dmr_id", 0);
    jr_str(t48_json_get(r, e, "contact"), e, "callsign", k->reply_call, sizeof k->reply_call);
    k->reply_slot = (int)jr_int_or(r, e, "slot", 0);
    const char *who = t48_json_get(c, e, "caller");
    k->caller_mode[0] = k->caller_call[0] = k->caller_name[0] = 0;
    k->caller_id = 0;
    k->caller_contact = 0;
    if (who) {
        jr_str(who, e, "mode", k->caller_mode, sizeof k->caller_mode);
        jr_str(who, e, "callsign", k->caller_call, sizeof k->caller_call);
        jr_str(who, e, "name", k->caller_name, sizeof k->caller_name);
        k->caller_id = (unsigned)jr_int_or(who, e, "dmr_id", 0);
        k->caller_contact = jr_bool_or(who, e, "contact", 0);
    }
    k->active = strcmp(state, "end") != 0;
    if (!k->active) k->end_ms = k->start_ms + ms;
}

static struct call *active_call(void)
{
    for (int i = 0; i < U.ncalls; i++) if (U.calls[i].active) return &U.calls[i];
    return NULL;
}

static void read_items(const char *m, const char *e)
{
    char src[24] = "";
    jr_str(m, e, "source", src, sizeof src);
    if ((U.sc == SC_SERVERS && strcmp(src, "servers")) || (U.sc == SC_MEMORIES && strcmp(src, "memories")) ||
        (U.sc == SC_TALKGROUP && strcmp(src, "contacts")) || (U.sc == SC_SETUPS && strcmp(src, "setups")) ||
        (U.sc == SC_ZONES && strcmp(src, "zones")) ||
        (U.sc == SC_MODULE || U.sc == SC_MENU))
        return;
    if (!strcmp(src, "setups") && !U.selected) {
        /* nothing chosen yet: the one the service prefers (the last used), else the first it has */
        char dev[24] = "", mode[12] = "";
        for (const char *v = t48_json_first(t48_json_get(m, e, "items"), e); v; v = t48_json_next(v, e)) {
            if (!jr_bool_or(v, e, "available", 1)) continue;
            if (!dev[0] || jr_bool_or(v, e, "preferred", 0)) {
                jr_str(v, e, "device", dev, sizeof dev);
                jr_str(v, e, "mode", mode, sizeof mode);
            }
        }
        if (dev[0]) req_select(dev, mode);
        if (U.sc != SC_SETUPS) return;
    }
    if (!strcmp(src, "memories")) {
        U.zones = (int)jr_int_or(m, e, "zones", 0);
        U.zone[0] = 0;
        jr_str(m, e, "zone", U.zone, sizeof U.zone);
    }
    /* an answer that did not hold every item goes on from where it stopped */
    int offset = (int)jr_int_or(m, e, "offset", 0), total = (int)jr_int_or(m, e, "total", 0);
    int keep_sel = U.nrows > 0;
    if (offset == 0 || offset != U.nrows) U.nrows = 0;
    else keep_sel = 1;
    int before = U.nrows;
    for (const char *v = t48_json_first(t48_json_get(m, e, "items"), e); v && U.nrows < LISTMAX; v = t48_json_next(v, e)) {
        struct row *r = &U.rows[U.nrows++];
        memset(r, 0, sizeof *r);
        if (!strcmp(src, "servers")) {
            char host[64] = "", link[12] = "", reason[48] = "";
            jr_str(v, e, "id", r->id, sizeof r->id);
            jr_str(v, e, "name", r->title, sizeof r->title);
            jr_str(v, e, "host", host, sizeof host);
            if (!jr_str(v, e, "detail", r->sub, sizeof r->sub)) snprintf(r->sub, sizeof r->sub, "%s:%lld", host, jr_int_or(v, e, "port", 0));
            if (!jr_bool_or(v, e, "available", 1)) { snprintf(r->right, sizeof r->right, "Full"); r->lamp = T48_UI_LIT; }
            else if (jr_int_or(v, e, "free", -1) >= 0) snprintf(r->right, sizeof r->right, "%lld free", jr_int_or(v, e, "free", 0));
            if (jr_bool_or(v, e, "active", 0)) {
                jr_str(v, e, "link", link, sizeof link);
                jr_str(t48_json_get(v, e, "link_reason"), e, "text", reason, sizeof reason);
                r->lamp = !strcmp(link, "up") ? T48_UI_GO : !strcmp(link, "connecting") ? T48_UI_LIT : T48_UI_STOP;
                snprintf(r->right, sizeof r->right, "%s", !strcmp(link, "up") ? "Linked" : !strcmp(link, "connecting") ? "Connecting" : reason[0] ? reason : "Not linked");
                if (!keep_sel) U.sel = U.nrows - 1;
            }
        } else if (!strcmp(src, "zones")) {
            /* a zone: its name and how many channels */
            r->value = (int)jr_int_or(v, e, "index", -1);
            jr_str(v, e, "name", r->title, sizeof r->title);
            int n = (int)jr_int_or(v, e, "count", 0);
            if (!n) snprintf(r->sub, sizeof r->sub, "No channels");
            else snprintf(r->sub, sizeof r->sub, "%d channel%s", n, n == 1 ? "" : "s");
            if (jr_bool_or(v, e, "active", 0)) { snprintf(r->right, sizeof r->right, "Now"); r->lamp = T48_UI_GO; if (!keep_sel) U.sel = U.nrows - 1; }
        } else if (!strcmp(src, "memories")) {
            r->value = (int)jr_int_or(v, e, "number", 0);
            char name[40] = "";
            jr_str(v, e, "name", name, sizeof name);
            snprintf(r->title, sizeof r->title, "%d  %s", r->value, name);
            char detail[sizeof r->sub] = "", mode[16] = "";
            jr_str(v, e, "detail", detail, sizeof detail);
            jr_str(v, e, "mode", mode, sizeof mode);
            /* a zone holds every mode: each says which */
            if (U.zone[0]) snprintf(r->sub, sizeof r->sub, "%s  -  %s", mode_word(mode), detail);
            else snprintf(r->sub, sizeof r->sub, "%s", detail);
            if (jr_bool_or(v, e, "active", 0)) { snprintf(r->right, sizeof r->right, "Now"); r->lamp = T48_UI_GO; if (!keep_sel) U.sel = U.nrows - 1; }
        } else if (!strcmp(src, "contacts") && (t48_json_get(v, e, "m17") || t48_json_get(v, e, "echolink") || t48_json_get(v, e, "allstar"))) {
            const char *c = t48_json_get(v, e, "m17");
            snprintf(r->mode, sizeof r->mode, "%s", c ? "m17" : t48_json_get(v, e, "echolink") ? "echolink" : "allstar");
            if (!c) c = t48_json_get(v, e, r->mode);
            char call[24] = "";
            jr_str(c, e, "callsign", call, sizeof call);
            snprintf(r->id, sizeof r->id, "%s", call);
            long long node = jr_int_or(c, e, "node", 0);
            if (node > 0) snprintf(r->sub, sizeof r->sub, "%s  -  node %lld", call, node);
            else snprintf(r->sub, sizeof r->sub, "%s", call);
            jr_str(v, e, "name", r->title, sizeof r->title);
            if (node_mode() && !strcmp(r->id, U.callsign)) { snprintf(r->right, sizeof r->right, "%s", !strcmp(U.link, "up") ? "Linked" : "In use"); r->lamp = T48_UI_GO; }
        } else if (!strcmp(src, "contacts")) {
            char kind[10] = "group";
            const char *d = t48_json_get(v, e, "dmr");
            jr_str(d, e, "kind", kind, sizeof kind);
            r->value = (int)jr_int_or(d, e, "dmr_id", 0);
            jr_str(v, e, "name", r->title, sizeof r->title);
            snprintf(r->sub, sizeof r->sub, "%s %d", !strcmp(kind, "private") ? "Private" : "Talkgroup", r->value);
            snprintf(r->id, sizeof r->id, "%s", kind);
        } else if (!strcmp(src, "setups")) {
            jr_str(v, e, "label", r->title, sizeof r->title);
            jr_str(v, e, "device", r->id, sizeof r->id);
            jr_str(v, e, "mode", r->mode, sizeof r->mode);
            r->value = jr_bool_or(v, e, "available", 1);
            if (!r->value) jr_str(v, e, "text", r->sub, sizeof r->sub);
            if (jr_bool_or(v, e, "active", 0)) { snprintf(r->right, sizeof r->right, "In use"); r->lamp = T48_UI_GO; if (!keep_sel) U.sel = U.nrows - 1; }
        }
    }
    if (U.sel >= U.nrows) U.sel = U.nrows ? U.nrows - 1 : 0;
    if (U.nrows > before && U.nrows < total && U.nrows < LISTMAX) req_list_from(src, U.nrows);
}

static void draw(void);

static void svc_message(char *m, size_t len)
{
    const char *e = m + len;
    char type[16] = "";
    jr_str(m, e, "type", type, sizeof type);
    if (!strcmp(type, "hello")) {
        U.hello = 1;
        req_tx_enable(U.tx_enabled);
    } else if (!strcmp(type, "state")) {
        const char *dev = t48_json_get(m, e, "device");
        U.selected = dev && !jr_is_null(dev, e);
        U.mode[0] = 0;
        jr_str(m, e, "mode", U.mode, sizeof U.mode);
        if (U.selected) read_form(t48_json_get(m, e, "form"), e);
        read_status(t48_json_get(m, e, "status"), e);
        for (int i = 0; i < U.ncalls; i++) U.calls[i].active = 0;
        const char *c = t48_json_get(m, e, "call");
        if (c && !jr_is_null(c, e)) read_call(c, e);
        if (!U.selected) req_list("setups");
        t48_timer(T_SDR, sdr() ? 50 : 0, sdr());
        if (sdr() && U.has_spectrum && !U.sp && !U.sp_asked) { REQ("spectrum"); jw_kstr(&w_, "state", "on"); SEND(); U.sp_asked = 1; }
    } else if (!strcmp(type, "form")) {
        read_form(m, e);
    } else if (!strcmp(type, "status")) {
        read_status(m, e);
        if (U.sc == SC_SERVERS) req_list("servers");
    } else if (!strcmp(type, "call")) {
        read_call(m, e);
    } else if (!strcmp(type, "items")) {
        read_items(m, e);
    } else if (!strcmp(type, "tuner")) {
        U.t.freq = jr_int_or(m, e, "frequency", U.t.freq);
        jr_str(m, e, "demod", U.t.mode, sizeof U.t.mode);
        U.t.filter = (int)jr_int_or(m, e, "filter", U.t.filter);
        U.t.bwlow = (int)jr_int_or(m, e, "bw_low", U.t.bwlow);
        U.t.bwhigh = (int)jr_int_or(m, e, "bw_high", U.t.bwhigh);
        U.t.step = (int)jr_int_or(m, e, "step", U.t.step);
        U.t.band = (int)jr_int_or(m, e, "band", U.t.band);
        U.t.center = jr_int_or(m, e, "center", U.t.center);
        U.t.span = jr_int_or(m, e, "span", U.t.span);
    } else if (!strcmp(type, "spectrum")) {
        /* the store of spectrum rows: shared memory the service fills */
        int fd = ipc_take_fd(&U.svc);
        long long size = jr_int_or(m, e, "size", 0);
        if (fd >= 0 && size == (long long)sizeof(sdr_spectrum) && !U.sp) {
            void *p = mmap(NULL, sizeof(sdr_spectrum), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (p != MAP_FAILED) U.sp = p;
        }
        if (fd >= 0) close(fd);
        if (U.sp && !U.wf) { U.wf = malloc(sizeof *U.wf); if (U.wf) sdr_waterfall_init(U.wf); }
    } else if (!strcmp(type, "nak")) {
        char text[64] = "";
        jr_str(m, e, "text", text, sizeof text);
        toast(text);
    }
}

/* ---------- drawing parts ---------- */

static const t48_font *F(int big_face, int small_face)
{
    static const t48_font *faces[] = {&t48_font_tiny, &t48_font_small, &t48_font_normal, &t48_font_bold, &t48_font_mono,
                                      &t48_font_head, &t48_font_big, &t48_font_huge};
    int f = U.big ? big_face : small_face;
    if (U.big && (f == T48_FACE_SMALL || f == T48_FACE_NORMAL)) f = T48_FACE_BOLD;   /* thin grey text is hard to read */
    return faces[f];
}

static const char *mode_label(void) { return rf() ? "Radio Foundry radio" : sdr() ? "SDR receiver" : m17() ? "M17 over IP" : ysf() ? "YSF over IP" : ds() ? "D-STAR over IP" : el() ? "EchoLink" : as() ? "AllStarLink" : "DMR over IP"; }
static const char *mode_short(void) { return rf() ? "Radio" : sdr() ? "SDR" : m17() ? "M17" : ysf() ? "YSF" : ds() ? "D-STAR" : el() ? "EchoLink" : as() ? "AllStar" : "DMR"; }
static const char *mode_word(const char *mode)
{
    return !strcmp(mode, "sdr") ? "SDR" : !strcmp(mode, "m17") ? "M17" : !strcmp(mode, "ysf") ? "YSF" : !strcmp(mode, "dstar") ? "D-STAR"
         : !strcmp(mode, "echolink") ? "EchoLink" : !strcmp(mode, "allstar") ? "AllStar" : "DMR";
}
/* the zone in use, for the main screen's memory line: "" without zones */
static void zone_words(char *b, size_t n) { if (U.zones) snprintf(b, n, "  -  %s", U.zone[0] ? U.zone : "All channels"); else b[0] = 0; }
/* the third key: what a call goes to. YSF has no destination: a reflector is a room, so it is the servers */
static const char *contact_word(void) { return rf() ? (rf_dmr() ? "Talkgroup" : "Monitor") : sdr() ? "Band" : m17() || ds() ? "Module" : ysf() ? "Reflector" : node_mode() ? "Node" : "Talkgroup"; }
/* YSF's line: every call is to ALL, with the DG-ID if one is set */
static void ysf_line(char *b, size_t n) { if (U.dg_id) snprintf(b, n, "To ALL  -  DG-ID %d", U.dg_id); else snprintf(b, n, "To ALL"); }

static int transmitting(void) { return !strcmp(U.ptt, "tx") || !strcmp(U.ptt, "keying"); }

static void mmss(char *b, size_t n, long long ms)
{
    if (ms < 0) ms = 0;
    snprintf(b, n, "%lld:%02lld", ms / 60000, ms / 1000 % 60);
}

static void hit(int x, int y, int w, int h, int act)
{
    if (U.nhits < 16) U.hits[U.nhits++] = (typeof(U.hits[0])){x, y, w, h, act};
}

/* the header: a lamp and the state, what it is, and on the right the route and the time.
 * Black while listening, green while receiving, red while transmitting. */
static void header(const char *word, const char *what, uint32_t ground, uint32_t ink, uint32_t dim, int lamp, int back)
{
    t48_surface *s = U.s;
    int h = t48_ui_head_h(), m = U.big ? 24 : 8;
    const t48_font *fw = F(T48_FACE_HEAD, T48_FACE_BOLD), *fs = F(T48_FACE_NORMAL, T48_FACE_SMALL);
    t48_fill(s, 0, 0, s->w, h, ground);
    if (th()->head_rule && ground == th()->head) t48_fill(s, 0, h - 1, s->w, 1, th()->line);
    int x = m;
    if (back) {
        t48_ui_chevron(s, x + 6, h / 2, U.big ? 8 : 5, -1, 3, ink);
        x += U.big ? 26 : 18;
        hit(0, 0, 130, h, A_BACK);
    } else if (lamp) {
        uint32_t c = lamp == T48_UI_GO ? th()->good : lamp == T48_UI_STOP ? th()->bad : th()->accent;
        t48_fill(s, x, h / 2 - (U.big ? 6 : 4), U.big ? 12 : 8, U.big ? 12 : 8, c);
        x += U.big ? 22 : 14;
    }
    x = t48_text(s, x, (h - fw->height) / 2, fw, ink, word);
    char clock[8];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(clock, sizeof clock, "%H:%M", &tm);
    int cw = t48_text_width(F(T48_FACE_BOLD, T48_FACE_BOLD), clock);
    t48_text(s, s->w - m - cw, (h - F(T48_FACE_BOLD, T48_FACE_BOLD)->height) / 2, F(T48_FACE_BOLD, T48_FACE_BOLD), ink, clock);
    int right = s->w - m - cw - (U.big ? 28 : 12);
    const char *r = NULL;
    if (!back) {
        if (transmitting()) r = !strcmp(U.route, "handset") ? "Handset mic" : !strcmp(U.route, "headset") ? "Headset mic" : "Speaker mic";
        else r = !strcmp(U.route, "handset") ? "Handset" : !strcmp(U.route, "headset") ? "Headset" : "Speaker";
        int rw = t48_text_width(fs, r);
        t48_text(s, right - rw, (h - fs->height) / 2, fs, ground == th()->head ? dim : ink, r);
        right -= rw + 16;
    }
    if (what && what[0]) t48_text_fit(s, x + (U.big ? 20 : 8), (h - fs->height) / 2, right - x - 24, fs, dim, what);
}

static void buttons(const char *const label[], const int act[], int n)
{
    t48_surface *s = U.s;
    if (!U.big) return;
    int m = 24, gap = 10, y = s->h - 24 - 64, w = (s->w - 2 * m - (n - 1) * gap) / n;
    for (int i = 0; i < n; i++) {
        int x = m + i * (w + gap);
        t48_ui_btn(s, x, y, w, 64, label[i], T48_UI_PLAIN);
        hit(x, y, w, 64, act[i]);
    }
}

static void softkeys(const char *a, const char *b, const char *c, const char *d)
{
    if (U.big || !t48_has_softkeys()) return;
    const char *l[4] = {a, b, c, d};
    t48_ui_softkeys(U.s, l, NULL);
}

static void toast_draw(void)
{
    if (!U.toast[0]) return;
    t48_surface *s = U.s;
    int y = U.big ? s->h - 24 - 64 - 48 : s->h - 32 - 26;
    int w = t48_ui_notice_width(U.toast);
    t48_ui_notice(s, (s->w - w) / 2, y, U.toast, T48_UI_LIT);
}

/* a state on a row: a lamp and a word in the row's own ink (t48_ui_tag assumes the ground) */
static int row_tag_width(const char *text) { return (U.big ? 20 : 14) + t48_text_width(F(T48_FACE_BOLD, T48_FACE_BOLD), text); }
static void row_tag(int x, int y, int h, const char *text, int lamp, uint32_t ink)
{
    const t48_font *f = F(T48_FACE_BOLD, T48_FACE_BOLD);
    int sq = U.big ? 10 : 8;
    uint32_t c = lamp == T48_UI_GO ? th()->good : lamp == T48_UI_STOP ? th()->bad : th()->accent;
    t48_fill(U.s, x, y + (h - sq) / 2, sq, sq, c);
    t48_text(U.s, x + sq + (U.big ? 10 : 6), y + (h - f->height) / 2, f, ink, text);
}

static const char *link_word(int *lamp)
{
    if (!strcmp(U.link, "up")) { *lamp = T48_UI_GO; return "Linked"; }
    if (!strcmp(U.link, "connecting")) { *lamp = T48_UI_LIT; return U.link_text[0] ? U.link_text : "Connecting"; }   /* trying again: why */
    if (!strcmp(U.link_code, "echolink.listening")) { *lamp = T48_UI_LIT; return U.link_text; }   /* logged in, no QSO */
    *lamp = T48_UI_STOP;
    return U.link_text[0] ? U.link_text : "Not linked";
}

/* a callsign as large as the screen allows: the big face, doubled on the T48S */
static void callsign(int cx, int y, const char *text, uint32_t ink, uint32_t ground)
{
    const t48_font *f = &t48_font_big;
    int w = t48_text_width(f, text), h = f->height, scale = U.big && w * 2 < U.s->w - 48 ? 2 : 1;
    if (scale == 1) { t48_text_centre(U.s, cx, y, f, ink, text); return; }
    static uint32_t px[400 * 60];
    t48_surface tmp = {px, w, h, w};
    if (w > 400 || h > 60) { t48_text_centre(U.s, cx, y, f, ink, text); return; }
    t48_fill(&tmp, 0, 0, w, h, ground);
    t48_text(&tmp, 0, 0, f, ink, text);
    t48_blit_scaled(U.s, cx - w, y, px, w, h, w, 2);
}

/* ---------- screens ---------- */

static void draw_main_sdr(void);

/* the radio's own line: its frequency and mode, and on DMR the talk target */
static void rf_line(char *b, size_t n)
{
    char f[24];
    snprintf(f, sizeof f, "%lld.%04lld", U.rf.rx_hz / 1000000, (U.rf.rx_hz % 1000000) / 100);
    if (rf_dmr()) snprintf(b, n, "%s MHz  -  DMR  -  %s %u%s%s", f, U.rf.target_private ? "Private" : "TG", U.rf.target,
                           U.rf.target_name[0] ? "  " : "", U.rf.target_name);
    else snprintf(b, n, "%s MHz  -  %s%s", f, U.rf.mode[0] ? U.rf.mode : "?", !strcmp(U.rf.mode, "fm") ? "  -  audio on the radio" : "");
    for (char *c = b; *c && !rf_dmr(); c++) if (*c >= 'a' && *c <= 'z' && (c == b || c[-1] == ' ') && !strncmp(c, "fm", 2)) { c[0] = 'F'; c[1] = 'M'; }
}

/* A RadioFoundry radio as its control head shows it: the radio and its link,
 * the channel, frequency and talk target, the signal and the battery. */
static void draw_main_rf(void)
{
    t48_surface *s = U.s;
    const t48_theme *t = th();
    int lamp, big = U.big, m = big ? 24 : 8;
    const char *lw = link_word(&lamp);
    const char *word = !strcmp(U.link, "up") ? (!strcmp(U.rf.state, "rx") ? "Receiving" : "Listening") : !strcmp(U.link, "connecting") ? "Connecting" : "No radio";
    char what[64], b[96];
    snprintf(what, sizeof what, "%s%s%s", U.rf.board[0] ? U.rf.board : "Radio Foundry", U.rf.version[0] ? "  -  " : "", U.rf.version);
    header(word, what, t->head, t->on_head, t->on_head_dim, !strcmp(U.link, "up") ? T48_UI_GO : T48_UI_LIT, 0);
    int hh = t48_ui_head_h();
    int y = hh + (big ? 16 : 6), rh = big ? 56 : 32;
    t48_ui_ink ink;
    const t48_font *fs = F(T48_FACE_SMALL, T48_FACE_SMALL), *fb = F(T48_FACE_BOLD, T48_FACE_BOLD);
    t48_ui_row(s, big ? 24 : 6, y, s->w - (big ? 48 : 12), rh, !big, &ink);
    int x = t48_text(s, m + (big ? 18 : 6), y + (rh - fs->height) / 2, fs, ink.dim, "Zone");
    snprintf(b, sizeof b, "%d  %s", U.rf.zone, U.rf.zone_name);
    t48_text_fit(s, x + (big ? 34 : 10), y + (rh - fb->height) / 2, s->w / 2, fb, ink.text, b);
    int tw = row_tag_width(lw);
    row_tag(s->w - m - (big ? 8 : 4) - tw, y, rh, lw, lamp, ink.text);
    hit(24, y, s->w - 48, rh, A_RF_ZONE);

    y += rh + (big ? 16 : 8);
    /* can it talk? only when it can't: on the right of the line above the channel */
    if (!U.tx_allowed && U.selected && !strcmp(U.link, "up")) {
        const char *word2 = !strcmp(U.tx_code, "tx_disabled") ? "TX off" : "No TX";
        int w2 = t48_ui_tag_width(word2);
        t48_ui_tag(s, s->w - m - w2, y - (t48_ui_tag_h() - fs->height) / 2, word2, T48_UI_LIT);
        if (big) t48_text_right(s, s->w - m - w2 - 12, y, fs, t->dim, U.tx_text);
    } else if (U.tx_allowed && U.selected && !strcmp(U.link, "up"))
        t48_text_right(s, s->w - m, y, fs, t->dim, "Hold Mute to talk");
    if (big) {
        if (U.rf.vfo) snprintf(b, sizeof b, "VFO");
        else snprintf(b, sizeof b, "Channel %d of %d", U.rf.position, U.rf.size);
        t48_text(s, m, y, fs, t->dim, b);
        y += fs->height + 4;
        t48_text_fit(s, m, y, s->w - 2 * m, &t48_font_big, t->text, U.rf.have ? U.rf.channel : "...");
        rf_line(b, sizeof b);
        t48_text_fit(s, m, y + t48_font_big.height + 6, s->w - 2 * m, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->dim, U.rf.have ? b : "");
        y += t48_font_big.height + 6 + fs->height + 14;
    } else {
        rf_line(b, sizeof b);
        t48_text_fit(s, m, y, s->w - 2 * m, fs, t->dim, b);
        y += fs->height + 2;
        t48_text_fit(s, m, y, s->w * 2 / 3, &t48_font_head, t->text, U.rf.have ? U.rf.channel : "...");
        y += t48_font_head.height + 4;
    }
    /* the signal, the power and the battery, on one line */
    if (U.rf.have) {
        int sx = m, sw = big ? 200 : 120, shh = big ? 12 : 8;
        int lvl = U.rf.rssi + 130;   /* -130 dBm nothing, -60 full */
        if (lvl < 0) lvl = 0;
        if (lvl > 70) lvl = 70;
        x = t48_text(s, sx, y, fs, t->dim, "Signal") + 10;
        t48_fill(s, x, y + (fs->height - shh) / 2, sw, shh, t->line);
        t48_fill(s, x, y + (fs->height - shh) / 2, sw * lvl / 70, shh, lvl > 30 ? t->good : t->accent);
        snprintf(b, sizeof b, "%d dBm   %s   Sq %d%s", U.rf.rssi, U.rf.power, U.rf.squelch, U.rf.monitor ? "   Monitor" : "");
        x = t48_text(s, x + sw + 10, y, fs, t->dim, b);
        if (U.rf.battery >= 0) { snprintf(b, sizeof b, "Battery %d%%", U.rf.battery); t48_text_right(s, s->w - m, y, fs, t->dim, b); }
    }
    /* last heard */
    y = big ? 300 : 150;
    t48_fill(s, m, y, s->w - 2 * m, 1, t->line);
    y += big ? 8 : 4;
    int lh = big ? 30 : 22;
    int shown = 0;
    for (int i = 0; i < U.ncalls && shown < (big ? 1 : 1); i++) {
        struct call *k = &U.calls[i];
        const t48_font *fn = F(T48_FACE_NORMAL, T48_FACE_SMALL);
        t48_text(s, m, y, fn, t->dim, k->active ? "Now" : k->hhmm);
        int dx = m + (big ? 340 : 210);   /* the caller and its name get the room; a talkgroup is short */
        t48_text_fit(s, m + (big ? 72 : 52), y, dx - m - (big ? 72 : 52) - 10, F(T48_FACE_BOLD, T48_FACE_BOLD), t->text, k->source);
        t48_text_fit(s, dx, y, s->w - m - dx, fn, t->text, k->destination);
        y += lh;
        shown++;
    }
    if (!shown) t48_text(s, m, y, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->faint, "Up and down: channel  -  number #: channel  -  145*525#: VFO");
    const char *L[] = {"Zone", "Mode", contact_word(), "Last heard", "Menu"};
    static const int A[] = {A_RF_ZONE, A_MODE, A_TALKGROUP, A_LASTHEARD, A_MENU};
    buttons(L, A, 5);
    softkeys("Zone", "Mode", contact_word(), "Menu");
}

static void draw_main_idle(void)
{
    if (sdr()) { draw_main_sdr(); return; }
    if (rf()) { draw_main_rf(); return; }
    t48_surface *s = U.s;
    const t48_theme *t = th();
    int lamp, big = U.big, m = big ? 24 : 8;
    const char *lw = link_word(&lamp);
    const char *word = !U.selected ? "No radio" : !strcmp(U.link, "up") ? "Listening" : !strcmp(U.link, "connecting") ? "Connecting"
                     : !strcmp(U.link_code, "echolink.listening") ? "Waiting" : "No link";
    char what[48];
    if (m17()) snprintf(what, sizeof what, "M17 over IP  -  Module %s", U.module);
    else if (el()) snprintf(what, sizeof what, "EchoLink  -  %s", U.callsign[0] ? U.callsign : "no node");
    else if (ysf()) snprintf(what, sizeof what, "YSF over IP  -  %s", U.server_name);
    else if (ds()) snprintf(what, sizeof what, "D-STAR over IP  -  Module %s", U.module);
    else if (as()) snprintf(what, sizeof what, "AllStarLink  -  %s%s", U.callsign[0] ? "node " : "", U.callsign[0] ? U.callsign : "no node");
    else snprintf(what, sizeof what, "%s", U.selected ? mode_label() : "");
    header(word, what, t->head, t->on_head, t->on_head_dim, !strcmp(U.link, "up") ? T48_UI_GO : T48_UI_LIT, 0);
    int hh = t48_ui_head_h();

    /* the server: only when it is not linked and something is wrong (it is in the Menu, too); the
     * header says Connecting while it is merely on its way, and EchoLink waiting for calls is fine */
    int y = hh + (big ? 16 : 6), rh = big ? 56 : 32;
    const t48_font *fs = F(T48_FACE_SMALL, T48_FACE_SMALL), *fb = F(T48_FACE_BOLD, T48_FACE_BOLD);
    int show_server = U.selected && strcmp(U.link, "up") && strcmp(U.link_code, "echolink.listening") &&
                      (strcmp(U.link, "connecting") || U.link_code[0]);
    if (show_server) {
        t48_ui_ink ink;
        t48_ui_row(s, big ? 24 : 6, y, s->w - (big ? 48 : 12), rh, !big, &ink);
        int x = t48_text(s, m + (big ? 18 : 6), y + (rh - fs->height) / 2, fs, ink.dim, "Server");
        t48_text_fit(s, x + (big ? 34 : 10), y + (rh - fb->height) / 2, s->w / 2, fb, ink.text, U.server_name);
        int tw = row_tag_width(lw);
        row_tag(s->w - m - (big ? 44 : 22) - tw, y, rh, lw, lamp, ink.text);
        t48_ui_chevron(s, s->w - m - (big ? 22 : 12), y + rh / 2, big ? 7 : 5, 1, 2, ink.text);
        hit(24, y, s->w - 48, rh, A_SERVERS);
        y += rh + (big ? 16 : 8);
    }

    /* the channel: its number, small, and the zone */
    char b[96];
    if (big) {
        char z[48];
        zone_words(z, sizeof z);
        int x = m;
        if (U.has_memory) { snprintf(b, sizeof b, "%03d", U.mem_number); x = t48_text(s, m, y, fs, t->faint, b) + 4; }
        /* after it: changed, and the zone; the zone alone when nothing else */
        const char *zn = z[0] ? z + 5 : "";   /* zone_words: "  -  Name" */
        if (!U.has_memory) snprintf(b, sizeof b, "No channel%s", z);
        else if (U.modified) snprintf(b, sizeof b, "changed%s", z);
        else snprintf(b, sizeof b, "%s", zn);
        t48_text_fit(s, x + 8, y, s->w - m - x - 8, fs, t->dim, b);
        if (U.zones) hit(m, y - 4, s->w - 2 * m, fs->height + 8, A_ZONES);   /* the zone: touched, the Zones list */
        y += fs->height + 4;
        t48_text_fit(s, m, y, s->w / 2, &t48_font_big, t->text, U.contact_name[0] && U.modified ? U.contact_name : U.has_memory ? U.mem_name : U.contact_name);
        if (m17()) snprintf(b, sizeof b, "To %s  -  Module %s  -  CAN %d", U.callsign, U.module, U.can);
        else if (ysf()) ysf_line(b, sizeof b);
        else if (ds()) snprintf(b, sizeof b, "To %s  -  Module %s", U.callsign, U.module);
        else if (node_mode()) snprintf(b, sizeof b, "Node %s", U.callsign);
        else snprintf(b, sizeof b, "%s %u  -  Slot %d", !strcmp(U.kind, "private") ? "Private call" : "Talkgroup", U.dmr_id, U.slot);
        t48_text(s, m, y + t48_font_big.height + 6, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->dim, b);
    } else {
        if (m17()) snprintf(b, sizeof b, "%03d%s  -  To %s  -  Module %s", U.mem_number, U.modified ? "*" : "", U.callsign, U.module);
        else if (node_mode()) snprintf(b, sizeof b, "%03d%s  -  Node %s", U.mem_number, U.modified ? "*" : "", U.callsign);
        else if (ysf()) { char l[32]; ysf_line(l, sizeof l); snprintf(b, sizeof b, "%03d%s  -  %s", U.mem_number, U.modified ? "*" : "", l); }
        else if (ds()) snprintf(b, sizeof b, "%03d%s  -  To %s  -  Module %s", U.mem_number, U.modified ? "*" : "", U.callsign, U.module);
        else snprintf(b, sizeof b, "%03d%s  -  %s %u  -  Slot %d", U.mem_number, U.modified ? "*" : "", !strcmp(U.kind, "private") ? "Private" : "TG",
                 U.dmr_id, U.slot);
        if (U.zone[0]) { char zb[sizeof b]; snprintf(zb, sizeof zb, "%s  -  %s", U.zone, b); snprintf(b, sizeof b, "%s", zb); }
        t48_text_fit(s, m, y, s->w - 2 * m, fs, t->dim, b);
        y += fs->height + 2;
        t48_text_fit(s, m, y, s->w * 2 / 3, &t48_font_head, t->text, ysf() || ds() ? (U.has_memory ? U.mem_name : U.server_name) : U.modified ? U.contact_name : U.mem_name);
    }
    /* can it talk? */
    int ty = big ? y + 12 : y + 4;
    if (!U.tx_allowed && U.selected) {
        const char *why = !strcmp(U.tx_code, "vocoder_missing") ? (strcmp(U.vocoder, "starting") ? "No vocoder found, so TX is off" : "Vocoder starting")
                        : !strcmp(U.tx_code, "tx_disabled") ? "Turned off in Menu" : !strcmp(U.tx_code, "link_down") ? "TX waits for the link" : "";
        const char *word2 = !strcmp(U.tx_code, "vocoder_missing") ? "No audio" : !strcmp(U.tx_code, "tx_disabled") ? "TX off" : U.tx_text;
        int w2 = t48_ui_tag_width(word2);
        t48_ui_tag(s, s->w - m - w2, ty, word2, T48_UI_LIT);
        if (big) t48_text_right(s, s->w - m, ty + t48_ui_tag_h() + 2, fs, t->dim, why);
    } else if (U.selected)   /* where the tag goes when it can't: Mute is the PTT */
        t48_text_right(s, s->w - m, ty + (t48_ui_tag_h() - fs->height) / 2, fs, t->dim, "Hold Mute to talk");

    /* last heard: a row more where the server is not shown */
    y = big ? 256 : 136;
    if (!show_server) y -= rh + (big ? 16 : 8);
    t48_fill(s, m, y, s->w - 2 * m, 1, t->line);
    y += big ? 10 : 6;
    if (big) { t48_text(s, m, y, fs, t->dim, "Last heard"); y += fs->height + 8; }
    int shown = 0, lh = big ? 32 : 24, max = show_server ? 2 : 3;
    for (int i = 0; i < U.ncalls && shown < max; i++) {
        struct call *k = &U.calls[i];
        const t48_font *fn = F(T48_FACE_NORMAL, T48_FACE_SMALL);
        t48_text(s, m, y, fn, t->dim, k->active ? "Now" : k->hhmm);
        int dx = m + (big ? 340 : 210);   /* the caller and its name get the room; a talkgroup is short */
        t48_text_fit(s, m + (big ? 72 : 52), y, dx - m - (big ? 72 : 52) - 10, F(T48_FACE_BOLD, T48_FACE_BOLD), t->text, k->source);
        t48_text_fit(s, dx, y, s->w - m - (big ? 70 : 44) - dx, fn, t->text, k->destination);
        long long len = (k->active ? t48_now_ms() : k->end_ms) - k->start_ms;
        mmss(b, sizeof b, len);
        t48_text_right(s, s->w - m, y, fn, t->text, b);
        y += lh;
        shown++;
    }
    if (!shown) t48_text(s, m, y, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->faint, "Nothing heard yet");

    const char *L[] = {"Channels", "Mode", contact_word(), "Last heard", "Menu"};
    static const int A[] = {A_MEMORY, A_MODE, A_TALKGROUP, A_LASTHEARD, A_MENU};
    buttons(L, A, 5);
    softkeys("Channels", "Mode", contact_word(), "Menu");
}

static void draw_main_rx(struct call *k)
{
    t48_surface *s = U.s;
    const t48_theme *t = th();
    int big = U.big;
    char what[96], b[64];
    if (big) snprintf(what, sizeof what, "Receiving  -  %s  -  %s", mode_label(), U.server_name);
    else snprintf(what, sizeof what, "%s  -  %s", mode_short(), U.server_name);
    header("RX", what, t->good, t->on_good, t->on_good, 0, 0);
    int cx = s->w / 2, y = big ? 116 : 46;
    const t48_font *fs = F(T48_FACE_NORMAL, T48_FACE_SMALL);
    t48_text_centre(s, cx, y, fs, t->dim, k->summary);
    y += fs->height + (big ? 10 : 4);
    callsign(cx, y, k->source, t->text, t->bg);
    y += t48_font_big.height * (big ? 2 : 1) + (big ? 10 : 6);
    t48_text_centre(s, cx, y, fs, t->dim, k->source_detail);
    y += fs->height + (big ? 22 : 10);
    /* the details on one line: talkgroup, slot, time, audio */
    mmss(b, sizeof b, t48_now_ms() - k->start_ms);
    const char *audio = strcmp(U.vocoder, "ready") ? "No audio" : NULL;
    const t48_font *fn = F(T48_FACE_NORMAL, T48_FACE_SMALL), *fb = F(T48_FACE_BOLD, T48_FACE_BOLD);
    int gap = big ? 28 : 14;
    int w = t48_text_width(fn, k->detail[0]) + gap + t48_text_width(fn, k->detail[1]) + gap + t48_text_width(fb, b);
    if (audio) w += gap + t48_ui_tag_width(audio);
    if (!big) w += gap + t48_text_width(fn, "OK to reply");
    int x = cx - w / 2;
    x = t48_text(s, x, y, fn, t->text, k->detail[0]) + gap;
    x = t48_text(s, x, y, fn, t->text, k->detail[1]) + gap;
    x = t48_text(s, x, y, fb, t->text, b) + gap;
    if (audio) x = t48_ui_tag(s, x, y - (t48_ui_tag_h() - fn->height) / 2, audio, T48_UI_LIT) + gap;
    if (!big) t48_text(s, x, y, fn, t->dim, "OK to reply");

    const char *L[] = {"Reply", "Channels", "Mode", contact_word(), "Last heard", "Menu"};
    static const int A[] = {A_REPLY, A_MEMORY, A_MODE, A_TALKGROUP, A_LASTHEARD, A_MENU};
    buttons(L, A, 6);
    softkeys("Channels", "Mode", contact_word(), "Menu");
}

static void draw_main_tx(void)
{
    t48_surface *s = U.s;
    const t48_theme *t = th();
    int big = U.big, m = big ? 24 : 8, keying = !strcmp(U.ptt, "keying");
    char b[96], c[32];
    long long ms = t48_now_ms() - U.tx_start_ms;
    mmss(c, sizeof c, ms);
    snprintf(b, sizeof b, keying ? "Keying" : "PTT held  -  %s", c);
    header(keying ? "..." : "TX", b, keying ? t->accent : t->bad, keying ? t->on_accent : t->on_bad, keying ? t->on_accent : t->on_bad, 0, 0);
    int y = t48_ui_head_h() + (big ? 24 : 8);
    const t48_font *fs = F(T48_FACE_NORMAL, T48_FACE_SMALL);
    snprintf(b, sizeof b, "Transmitting via %s%s", U.server_name, U.has_memory ? "" : "");
    t48_text_fit(s, m, y, s->w - 2 * m, fs, t->dim, b);
    y += fs->height + 6;
    /* who it goes to; YSF and D-STAR go to a room, so the memory (or the server) as on the main screen */
    t48_text_fit(s, m, y, s->w - 2 * m, big ? &t48_font_big : &t48_font_head, t->text,
                 rf() ? U.rf.channel : ysf() || ds() ? (U.has_memory ? U.mem_name : U.server_name) : U.contact_name);
    y += (big ? t48_font_big.height : t48_font_head.height) + 8;
    if (rf()) rf_line(b, sizeof b);
    else if (m17()) snprintf(b, sizeof b, "To %s  -  Module %s%s", U.callsign, U.module, U.can ? "  -  CAN set" : "");
    else if (ysf()) ysf_line(b, sizeof b);
    else if (ds()) snprintf(b, sizeof b, "To %s  -  Module %s", U.callsign, U.module);
    else if (node_mode()) snprintf(b, sizeof b, "Node %s", U.callsign);
    else snprintf(b, sizeof b, "%s %u  -  Slot %d", !strcmp(U.kind, "private") ? "Private call" : "Talkgroup", U.dmr_id, U.slot);
    t48_text(s, m, y, fs, t->text, b);
    y += fs->height + (big ? 24 : 10);
    t48_fill(s, m, y, s->w - 2 * m, 1, t->line);
    y += big ? 24 : 10;
    /* the time-out */
    long long left = U.tx_timeout * 1000LL - ms;
    mmss(c, sizeof c, left);
    snprintf(b, sizeof b, "Time-out in %s", c);
    const t48_font *fsm = F(T48_FACE_SMALL, T48_FACE_SMALL);
    int lw = t48_text(s, m, y, fsm, t->dim, b) + 16;
    snprintf(b, sizeof b, "%d s", U.tx_timeout);
    int rw = t48_text_width(fsm, b);
    t48_text_right(s, s->w - m, y, fsm, t->dim, b);
    int bw = s->w - m - rw - 16 - lw;
    t48_fill(s, lw, y + fsm->height / 2 - 3, bw, 6, t->panel);
    int done = U.tx_timeout ? (int)(bw * (ms / 1000.0) / U.tx_timeout) : 0;
    t48_fill(s, lw, y + fsm->height / 2 - 3, done > bw ? bw : done < 0 ? 0 : done, 6, t->accent);
    y += fsm->height + (big ? 22 : 8);
    /* the level going out: segments from -40 dB to 0, green, then amber from
     * -12, red from -3, with the recent peak held */
    {
        int segs = big ? 40 : 30, x0 = t48_text(s, m, y, fsm, t->dim, "Mic") + 16, sh = big ? 18 : 12;
        int w = s->w - m - x0 - (big ? 70 : 50), sw = w / segs;
        int lit = (U.tx_db + 40) * segs / 40, hold = (U.tx_db_hold + 40) * segs / 40;
        for (int i = 0; i < segs; i++) {
            int db = -40 + 40 * (i + 1) / segs;
            uint32_t c = db > -3 ? t->bad : db > -12 ? t->accent : t->good;
            int on = keying ? 0 : i < lit || i == hold - 1;
            t48_fill(s, x0 + i * sw, y + (fsm->height - sh) / 2, sw - (big ? 3 : 2), sh, on ? c : t->panel);
        }
        snprintf(b, sizeof b, "%d dB", U.tx_db < -40 ? -40 : U.tx_db);
        t48_text_right(s, s->w - m, y, fsm, t->dim, b);
    }
    y += fsm->height + (big ? 22 : 8);
    t48_text(s, m, y, fs, t->dim, "Release Mute to stop");
    softkeys("", "", "", "");
}

/* ---------- an SDR receiver ---------- */

/* The receiver's screens, as the UberSDR app has them: the same waterfall
 * (lib/sdr's, drawn from the store the service fills), the same tuning rules
 * (lib/sdr's, applied by the service), the same keys and touches. */

#define HOLD_DELAY_MS 400
#define HOLD_MIN_MS 40

/* the S-meter: signal over noise, 0 to 40 dB, as the UberSDR app draws it */
static void sdr_smeter(int x, int y, int w, int h)
{
    const t48_theme *t = th();
    t48_fill(U.s, x, y, w, h, t->line);
    if (U.sig_have) {
        int snr = U.sig_power - U.sig_noise;
        if (snr < 0) snr = 0;
        if (snr > 40) snr = 40;
        t48_fill(U.s, x, y, w * snr / 40, h, snr > 10 ? t->good : t->bad);
    }
}

/* the waterfall with its scale above it and the passband over it; 0 if there is nothing yet */
static int sdr_wf_area(int x, int y, int w, int scale_h, int h)
{
    const t48_theme *t = th();
    long long span = U.t.span > 0 ? U.t.span : SDR_TOP_HZ;
    int ok = 0;
    sdr_waterfall_scale(U.s, x, y, w, scale_h, U.t.center, span);
    y += scale_h;
    if (!U.sp || !U.wf || !sdr_waterfall_draw(U.wf, U.sp, U.s, x, y, w, h, U.t.center, U.t.span, &ok)) {
        t48_fill(U.s, x, y, w, h, t->bg);
        t48_text_centre(U.s, x + w / 2, y + h / 2 - 8, &t48_font_normal, t->dim,
                        !U.has_spectrum ? "No spectrum from this receiver" : ok ? "Waiting for spectrum" : strcmp(U.link, "up") ? "Connecting..." : "Waiting for spectrum");
        return 0;
    }
    sdr_waterfall_passband(U.s, x, y, w, h, U.t.center, span, U.t.freq, U.t.bwlow, U.t.bwhigh);
    if (U.sp) U.sp_seen = U.sp->serial;
    return 1;
}

static const char *sdr_mode_label(void) { return sdr_modes[sdr_mode_index(U.t.mode)].label; }

static void draw_main_sdr(void)
{
    t48_surface *s = U.s;
    const t48_theme *t = th();
    int lamp, big = U.big, m = big ? 24 : 8;
    const char *lw = link_word(&lamp);
    const char *word = !strcmp(U.link, "up") ? "Listening" : !strcmp(U.link, "connecting") ? "Connecting" : "No link";
    char what[64], f[24], bw[16], b[96];
    snprintf(what, sizeof what, "SDR receiver  -  %s", U.server_name);
    header(word, what, t->head, t->on_head, t->on_head_dim, !strcmp(U.link, "up") ? T48_UI_GO : T48_UI_LIT, 0);
    int y = t48_ui_head_h() + (big ? 16 : 4);
    const t48_font *fs = F(T48_FACE_SMALL, T48_FACE_SMALL), *fb = F(T48_FACE_BOLD, T48_FACE_BOLD);
    sdr_fmt_freq(f, sizeof f, U.t.freq);
    sdr_fmt_width(bw, sizeof bw, U.t.bwhigh - U.t.bwlow);
    if (big) {
        /* the receiver, as a server row */
        int rh = 56;
        t48_ui_ink ink;
        t48_ui_row(s, 24, y, s->w - 48, rh, 0, &ink);
        int x = t48_text(s, m + 18, y + (rh - fs->height) / 2, fs, ink.dim, "Receiver");
        t48_text_fit(s, x + 34, y + (rh - fb->height) / 2, s->w / 2, fb, ink.text, U.server_name);
        int tw = row_tag_width(lw);
        row_tag(s->w - m - 44 - tw, y, rh, lw, lamp, ink.text);
        t48_ui_chevron(s, s->w - m - 22, y + rh / 2, 7, 1, 2, ink.text);
        hit(24, y, s->w - 48, rh, A_SERVERS);
        y += rh + 10;
        char z[48];
        zone_words(z, sizeof z);
        if (U.has_memory) snprintf(b, sizeof b, "%03d%s  -  %s%s", U.mem_number, U.modified ? ", changed" : "", U.mem_name, z);
        else snprintf(b, sizeof b, "No channel%s", z);
        t48_text_fit(s, m, y, s->w - 2 * m, fs, t->dim, b);
        if (U.zones) hit(m, y - 4, s->w - 2 * m, fs->height + 8, A_ZONES);
        int fw = t48_text(s, m, y + fs->height + 2, &t48_font_big, t->text, f);
        t48_text(s, fw + 8, y + fs->height + 2 + t48_font_big.height - 26, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->dim, "MHz");
        hit(m, y + fs->height, fw - m, t48_font_big.height, A_SDR_FREQ);
        t48_text_right(s, s->w - m, y, fb, t->text, sdr_mode_label());
        snprintf(b, sizeof b, "%s  Step %s", bw, sdr_step_labels[U.t.step]);
        t48_text_right(s, s->w - m, y + fb->height + 4, fs, t->dim, b);
        sdr_smeter(s->w - m - 150, y + fb->height + fs->height + 14, 150, 8);
        y += fs->height + t48_font_big.height + 14;
        sdr_wf_area(m, y, s->w - 2 * m, 18, s->h - 24 - 64 - 14 - y - 18);
        hit(m, y, s->w - 2 * m, s->h - 24 - 64 - 14 - y, A_WATERFALL);
        const char *L[] = {"Channels", "Mode", "Band", "Waterfall", "Menu"};
        static const int A[] = {A_MEMORY, A_MODE, A_TALKGROUP, A_WATERFALL, A_MENU};
        buttons(L, A, 5);
    } else {
        if (U.has_memory) snprintf(b, sizeof b, "%03d%s  -  %s", U.mem_number, U.modified ? "*" : "", U.mem_name);
        else snprintf(b, sizeof b, "%s", U.server_name);
        t48_text_fit(s, m, y, s->w - 2 * m, fs, t->dim, b);
        y += fs->height;
        int fw = t48_text(s, m, y, &t48_font_head, t->text, f);
        t48_text(s, fw + 6, y + t48_font_head.height - 14, &t48_font_small, t->faint, "MHz");
        snprintf(b, sizeof b, "%s %s", sdr_mode_label(), bw);
        t48_text_right(s, s->w - m, y, fb, t->text, b);
        sdr_smeter(s->w - m - 70, y + fb->height + 4, 70, 5);
        y += t48_font_head.height + 4;
        sdr_wf_area(m, y, s->w - 2 * m, 14, s->h - T48_UI_BAR_H - 4 - y - 14);
        softkeys("Channels", "Mode", "Band", "Menu");
    }
}

/* the waterfall screen: the UberSDR app's receiver screen, laid out alike */
typedef struct sdr_layout {
    int x, w, status_y, status_h, scale_y, scale_h, wf_y, wf_h, band_y, band_h, ctrl_y, ctrl_h, footer_y, footer_h;
} sdr_layout;

static sdr_layout sdr_place(void)
{
    sdr_layout l;
    int small = !U.big, bar = small ? T48_UI_BAR_H : 0;
    l.status_h = small ? 30 : 54;
    l.scale_h = small ? 14 : 18;
    l.band_h = small ? 0 : 36;
    l.ctrl_h = small ? 0 : 44;
    l.footer_h = 22;
    l.x = small ? 8 : 16;
    l.w = U.s->w - 2 * l.x;
    l.status_y = t48_ui_head_h();
    l.scale_y = l.status_y + l.status_h;
    l.wf_y = l.scale_y + l.scale_h;
    l.wf_h = U.s->h - bar - l.footer_h - l.band_h - l.ctrl_h - l.wf_y - (small ? 12 : 14);
    if (l.wf_h < 40) l.wf_h = 40;
    l.band_y = l.wf_y + l.wf_h + 4;
    l.ctrl_y = l.band_y + l.band_h + 4;
    l.footer_y = U.s->h - bar - l.footer_h;
    return l;
}

/* the control row: the modes, BW, Step, zoom out and in, Save */
enum { C_MODE0 = 0, C_BW = 16, C_STEP, C_ZOOMOUT, C_ZOOMIN, C_SAVE };
typedef struct sdr_ctl { int act, x, w; } sdr_ctl;
static int sdr_ctls(const sdr_layout *l, sdr_ctl *r)
{
    int n = 0, x = l->x, gap = 4;
    for (int i = 0; i < sdr_mode_count; i++) { r[n++] = (sdr_ctl){C_MODE0 + i, x, 64}; x += 64 + gap; }
    r[n++] = (sdr_ctl){C_BW, x, 84}; x += 84 + gap;
    r[n++] = (sdr_ctl){C_STEP, x, 86}; x += 86 + gap;
    r[n++] = (sdr_ctl){C_ZOOMOUT, x, 40}; x += 40 + gap;
    r[n++] = (sdr_ctl){C_ZOOMIN, x, 40}; x += 40 + gap;
    r[n++] = (sdr_ctl){C_SAVE, x, l->x + l->w - x};
    return n;
}

static void draw_sdr_waterfall(void)
{
    t48_surface *s = U.s;
    const t48_theme *t = th();
    sdr_layout l = sdr_place();
    char f[24], bw[16], b[96];
    int mi = sdr_mode_index(U.t.mode), small = !U.big;
    header("Waterfall", U.server_name, t->head, t->on_head, t->on_head_dim, 0, 1);
    sdr_fmt_freq(f, sizeof f, U.t.freq);
    sdr_fmt_width(bw, sizeof bw, U.t.bwhigh - U.t.bwlow);
    int fw = t48_text(s, l.x, l.status_y + (small ? 0 : 2), small ? &t48_font_head : &t48_font_big, t->text, f);
    t48_text(s, l.x + fw + 6, l.status_y + (small ? 12 : 22), &t48_font_small, t->faint, "MHz");
    if (!small) {
        t48_text_right(s, l.x + l.w, l.status_y + 2, &t48_font_bold, t->dim, sdr_modes[mi].label);
        t48_text_right(s, l.x + l.w, l.status_y + 24, &t48_font_small, t->faint, bw);
        sdr_smeter(l.x + l.w - 130, l.status_y + 42, 118, 8);
    } else {
        sdr_smeter(l.x + l.w - 70, l.status_y + 24, 66, 5);
    }
    sdr_wf_area(l.x, l.scale_y, l.w, l.scale_h, l.wf_h);
    if (!small) {
        int bw2 = l.w / sdr_band_count;
        for (int i = 0; i < sdr_band_count; i++)
            t48_ui_btn(s, l.x + i * bw2, l.band_y, bw2 - 4, l.band_h, sdr_bands[i].name, i == U.t.band ? T48_UI_FIRST : T48_UI_PLAIN);
        sdr_ctl r[16];
        int n = sdr_ctls(&l, r);
        for (int i = 0; i < n; i++) {
            if (r[i].act < C_BW) { t48_ui_btn(s, r[i].x, l.ctrl_y, r[i].w, l.ctrl_h, sdr_modes[r[i].act].label, r[i].act == mi ? T48_UI_FIRST : T48_UI_PLAIN); continue; }
            if (r[i].act == C_BW) snprintf(b, sizeof b, "BW %s", bw);
            else if (r[i].act == C_STEP) snprintf(b, sizeof b, "Step %s", sdr_step_labels[U.t.step]);
            else snprintf(b, sizeof b, "%s", r[i].act == C_ZOOMOUT ? "-" : r[i].act == C_ZOOMIN ? "+" : U.has_memory ? "Save" : "Save new");
            t48_ui_btn(s, r[i].x, l.ctrl_y, r[i].w, l.ctrl_h, b, T48_UI_PLAIN);
        }
        t48_text_centre(s, s->w / 2, l.footer_y + 4, &t48_font_small, t->dim,
                        t48_has_touch() ? "Tap to tune, drag to pan, tap the frequency for kHz. Arrows tune; hold to scroll." : "Arrows tune, hold to scroll. Up/Down zoom. OK: kHz. X: back.");
    } else {
        snprintf(b, sizeof b, "%s  %s  %s  Step %s", U.t.band >= 0 ? sdr_bands[U.t.band].name : "Free", sdr_modes[mi].label, bw, sdr_step_labels[U.t.step]);
        t48_text_centre(s, s->w / 2, l.footer_y + 3, &t48_font_small, t->dim, b);
        if (U.soft_page == 0) softkeys("Mode", "Filter", "Band", "More");
        else {
            char st[16];
            snprintf(st, sizeof st, "Step %s", sdr_step_labels[U.t.step]);
            softkeys(st, "Save", "Zoom", "Back");
        }
    }
}

static void sdr_bands_rows(void)
{
    U.nrows = 0;
    for (int i = 0; i < sdr_band_count && U.nrows < LISTMAX; i++) {
        struct row *r = &U.rows[U.nrows++];
        char lo[16], hi[16];
        memset(r, 0, sizeof *r);
        r->value = i;
        snprintf(r->title, sizeof r->title, "%s", sdr_bands[i].name);
        sdr_fmt_mhz(lo, sizeof lo, sdr_bands[i].low);
        sdr_fmt_mhz(hi, sizeof hi, sdr_bands[i].high);
        snprintf(r->sub, sizeof r->sub, "%s to %s MHz  -  %s", lo, hi, sdr_modes[sdr_mode_index(sdr_bands[i].mode)].label);
        if (i == U.t.band) { snprintf(r->right, sizeof r->right, "Now"); r->lamp = T48_UI_GO; }
    }
}

static void sdr_open_kbd(void)
{
    char text[16];
    snprintf(text, sizeof text, "%lld", U.t.freq / 1000);
    t48_kbd_open(&U.kbd, "Frequency, kHz", text, 5, T48_KBD_DIGITS);
}

/* the frequency keyboard's answer; 1 when it has closed */
static int sdr_kbd(int r, int back_to)
{
    if (r == T48_KBD_DONE) {
        long long khz = strtoll(t48_kbd_text(&U.kbd), NULL, 10);
        if (khz < 0) khz = 0;
        if (khz > 30000) khz = 30000;
        /* a typed frequency is a "go to": in the middle of a view that can resolve it */
        req_tune_ll("go", khz * 1000);
    }
    if (r == T48_KBD_DONE || r == T48_KBD_CANCEL) { U.sc = (enum screen)back_to; return 1; }
    return 0;
}
static int kbd_from = SC_MAIN;

static void sdr_step_next(void) { req_tune_str("step", "next"); }

/* a tuning key pressed: once now, then faster the longer it is held, as the UberSDR app does */
static void sdr_tune_key(int code, int down)
{
    if (down) {
        long long st = sdr_steps[U.t.step];
        req_tune_ll("by", code == T48_KEY_LEFT ? -st : st);
        U.hold_key = code;
        U.hold_next = t48_now_ms() + HOLD_DELAY_MS;
        U.hold_n = 0;
    } else if (U.hold_key == code) {
        U.hold_key = 0;
    }
}

static void sdr_hold_tick(void)
{
    long long now, step;
    int n, iv;
    if (!U.hold_key) return;
    if (!sdr() || (U.sc != SC_MAIN && U.sc != SC_WATERFALL)) { U.hold_key = 0; return; }
    now = t48_now_ms();
    if (now < U.hold_next) return;
    n = U.hold_n++;
    step = sdr_steps[U.t.step];
    if (n >= 12) step *= 4;
    else if (n >= 6) step *= 2;
    req_tune_ll("by", U.hold_key == T48_KEY_LEFT ? -step : step);
    iv = 160 - n * 8;
    if (iv < HOLD_MIN_MS) iv = HOLD_MIN_MS;
    U.hold_next = now + iv;
}

static void sdr_save(void)
{
    if (U.has_memory) { req_save(); toast("Saved to the channel"); }
    else { req_save_new(); toast("Saved as a new channel"); }
}

/* the waterfall screen's touches, by its layout, as the UberSDR app's */
static void sdr_touch(int state, int x, int y)
{
    sdr_layout l = sdr_place();
    if (state == T48_TOUCH_DOWN) {
        if (y < t48_ui_head_h()) { if (x < 130) U.sc = SC_MAIN; return; }
        if (y >= l.status_y && y < l.status_y + l.status_h) { kbd_from = SC_WATERFALL; sdr_open_kbd(); U.sc = SC_FREQ; return; }
        if (y >= l.wf_y && y < l.wf_y + l.wf_h) {
            U.dragging = 1; U.drag_x = x; U.drag_moved = 0; U.drag_center = U.t.center;
            return;
        }
        if (l.band_h && y >= l.band_y && y < l.band_y + l.band_h) {
            int bw = l.w / sdr_band_count, i = (x - l.x) / bw;
            if (i >= 0 && i < sdr_band_count) req_tune_ll("band", i);
            return;
        }
        if (l.ctrl_h && y >= l.ctrl_y && y < l.ctrl_y + l.ctrl_h) {
            sdr_ctl r[16];
            int n = sdr_ctls(&l, r);
            for (int i = 0; i < n; i++) {
                if (x < r[i].x || x >= r[i].x + r[i].w) continue;
                if (r[i].act < C_BW) req_tune_str("demod", sdr_modes[r[i].act].key);
                else if (r[i].act == C_BW) req_tune_str("filter", "next");
                else if (r[i].act == C_STEP) sdr_step_next();
                else if (r[i].act == C_ZOOMIN) req_zoom(0.5);
                else if (r[i].act == C_ZOOMOUT) req_zoom(2.0);
                else if (r[i].act == C_SAVE) sdr_save();
                return;
            }
        }
    } else if (state == T48_TOUCH_MOVE && U.dragging) {
        if (x > U.drag_x + 8 || x < U.drag_x - 8) U.drag_moved = 1;
    } else if (state == T48_TOUCH_UP && U.dragging) {
        int dx = x - U.drag_x;
        U.dragging = 0;
        if (U.drag_moved) {
            req_pan(dx, l.w, U.drag_center);
        } else {
            long long span = U.t.span > 0 ? U.t.span : 200000;
            long long low = U.t.center - span / 2;
            req_tune_ll("to", low + (long long)(x - l.x) * span / l.w);
        }
    }
}

/* the waterfall screen's keys, as the UberSDR app's receiver screen's; 1: handled */
static int sdr_wf_key(int code, int down, int soft)
{
    if (code == T48_KEY_LEFT || code == T48_KEY_RIGHT) { sdr_tune_key(code, down); return 1; }
    if (!down) return 1;
    if (soft >= 0) {
        if (U.soft_page == 0) {
            if (soft == 0) req_tune_str("demod", "next");
            else if (soft == 1) req_tune_str("filter", "next");
            else if (soft == 2) req_tune_str("band", "next");
            else U.soft_page = 1;
        } else {
            if (soft == 0) sdr_step_next();
            else if (soft == 1) sdr_save();
            else if (soft == 2) { REQ("tune"); jw_kbool(&w_, "zoom_cycle", 1); SEND(); }
            else U.soft_page = 0;
        }
        return 1;
    }
    if (code == T48_KEY_UP) req_zoom(0.5);
    else if (code == T48_KEY_DOWN) req_zoom(2.0);
    else if (code == T48_KEY_OK) { kbd_from = SC_WATERFALL; sdr_open_kbd(); U.sc = SC_FREQ; }
    else if (code == '#') sdr_step_next();
    else if (code == T48_KEY_BACK) { U.soft_page = 0; U.sc = SC_MAIN; }
    return 1;
}

static void list_screen(const char *title, const char *what, int lamp_col)
{
    t48_surface *s = U.s;
    const t48_theme *t = th();
    int big = U.big;
    (void)lamp_col;
    header(title, what, t->head, t->on_head, t->on_head_dim, 0, 1);
    int y = t48_ui_head_h() + (big ? 8 : 4), rh = big ? 64 : 34, m = big ? 16 : 4;
    int bottom = big ? s->h - 24 - 64 - 12 : s->h - T48_UI_BAR_H - 4;
    int fit = (bottom - y) / (rh + (big ? 6 : 2));
    int first = U.sel >= fit ? U.sel - fit + 1 : 0;
    const t48_font *ft = F(T48_FACE_BOLD, T48_FACE_BOLD), *fs = F(T48_FACE_SMALL, T48_FACE_TINY);
    for (int i = first; i < U.nrows && i < first + fit; i++) {
        struct row *r = &U.rows[i];
        t48_ui_ink ink;
        t48_ui_row(s, m, y, s->w - 2 * m, rh, i == U.sel, &ink);
        int sub = big && r->sub[0];
        int ty = sub ? y + 10 : y + (rh - ft->height) / 2;
        t48_text_fit(s, m + (big ? 18 : 8), ty, s->w / 2, ft, ink.text, r->title);
        if (sub) t48_text_fit(s, m + 18, ty + ft->height + 4, s->w / 2, fs, ink.dim, r->sub);
        if (r->right[0]) {
            if (r->lamp) {
                int w = row_tag_width(r->right);
                row_tag(s->w - m - (big ? 18 : 8) - w, y, rh, r->right, r->lamp, ink.text);
            } else {
                t48_text_right(s, s->w - m - (big ? 18 : 8), y + (rh - ft->height) / 2, F(T48_FACE_NORMAL, T48_FACE_SMALL), ink.dim, r->right);
            }
        }
        hit(m, y, s->w - 2 * m, rh, A_ROW + i);
        y += rh + (big ? 6 : 2);
    }
    if (!U.nrows) t48_text_centre(s, s->w / 2, y + 20, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->dim,
                                  U.sc == SC_MEMORIES && U.zone[0] ? "Nothing in this zone" : "Nothing here");
}

static int list_first(void)
{
    int big = U.big, y = t48_ui_head_h() + (big ? 8 : 4), rh = big ? 64 : 34;
    int bottom = big ? U.s->h - 24 - 64 - 12 : U.s->h - T48_UI_BAR_H - 4;
    int fit = (bottom - y) / (rh + (big ? 6 : 2));
    return U.sel >= fit ? U.sel - fit + 1 : 0;
}

static int can_add(const struct call *k);

static void draw_lastheard(void)
{
    t48_surface *s = U.s;
    const t48_theme *t = th();
    int big = U.big, m = big ? 24 : 6;
    char since[32], b[32];
    time_t now = time(NULL) - (t48_now_ms() - U.since_ms) / 1000;
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(since, sizeof since, "since %H:%M", &tm);
    header("Last heard", since, t->head, t->on_head, t->on_head_dim, 0, 1);
    const t48_font *fn = F(T48_FACE_NORMAL, T48_FACE_SMALL), *fb = F(T48_FACE_BOLD, T48_FACE_BOLD), *fs = F(T48_FACE_SMALL, T48_FACE_TINY);
    int y = t48_ui_head_h() + (big ? 8 : 4);
    int cx[5] = {m, big ? 120 : 52, big ? 330 : 210, big ? 510 : 0, big ? 656 : 0};
    if (big) {
        t48_text(s, cx[0], y, fs, t->dim, "Time");
        t48_text(s, cx[1], y, fs, t->dim, "Caller");
        t48_text(s, cx[2], y, fs, t->dim, "Name");
        t48_text(s, cx[3], y, fs, t->dim, by_call() || ysf() || ds() ? "To" : "Talkgroup");
        t48_text(s, cx[4], y, fs, t->dim, m17() ? "CAN" : ysf() ? "DG-ID" : ds() ? "Module" : node_mode() ? "Codec" : "Slot");
        t48_text_right(s, s->w - m, y, fs, t->dim, "Length");
        y += fs->height + 6;
    }
    int rh = big ? 45 : 26, bottom = big ? s->h - 24 - 64 - 12 : s->h - T48_UI_BAR_H;
    int fit = (bottom - y) / rh, first = U.sel >= fit ? U.sel - fit + 1 : 0;
    for (int i = first; i < U.ncalls && i < first + fit; i++) {
        struct call *k = &U.calls[i];
        t48_ui_ink ink;
        if (i == U.sel) t48_ui_row(s, 0, y, s->w, rh, 1, &ink);
        else { ink.text = t->text; ink.dim = t->dim; ink.faint = t->faint; t48_fill(s, m, y + rh - 1, s->w - 2 * m, 1, t->line); }
        int ty = y + (rh - fn->height) / 2;
        if (k->active) { t48_fill(s, cx[0], ty + fn->height / 2 - 5, 10, 10, t->good); t48_text(s, cx[0] + 18, ty, fn, i == U.sel ? ink.text : t->good, "Now"); }
        else t48_text(s, cx[0], ty, fn, ink.dim, k->hhmm);
        t48_text_fit(s, cx[1], ty, cx[2] - cx[1] - 8, fb, ink.text, k->source);
        if (big) {
            t48_text_fit(s, cx[2], ty, cx[3] - cx[2] - 8, fn, ink.dim, k->source_detail);
            snprintf(b, sizeof b, "%s", k->destination);
            t48_text_fit(s, cx[3], ty, cx[4] - cx[3] - 8, fn, ink.text, b);
            const char *d1 = k->detail[1];
            if (!strncmp(d1, "Slot ", 5)) d1 += 5;
            else if (!strncmp(d1, "CAN ", 4)) d1 += 4;
            else if (!strncmp(d1, "DG-ID ", 6)) d1 += 6;
            else if (!strncmp(d1, "Module ", 7)) d1 += 7;
            t48_text(s, cx[4], ty, fn, ink.text, d1);
        } else {
            t48_text_fit(s, cx[2], ty, s->w - cx[2] - 60, fn, ink.text, k->destination);
        }
        mmss(b, sizeof b, (k->active ? t48_now_ms() : k->end_ms) - k->start_ms);
        t48_text_right(s, s->w - m, ty, k->active ? fb : fn, ink.text, b);
        hit(0, y, s->w, rh, A_ROW + i);
        y += rh;
    }
    if (!U.ncalls) t48_text_centre(s, s->w / 2, y + 30, fn, t->dim, "Nothing heard yet");
    int add = U.sel < U.ncalls && can_add(&U.calls[U.sel]);
    const char *L[] = {"Reply", "Add contact", contact_word(), "Clear"};
    static const int A[] = {A_REPLY, A_ADD_CONTACT, A_TALKGROUP, A_CLEAR};
    if (add) buttons(L, A, 4);
    else { const char *L2[] = {"Reply", contact_word(), "Clear"}; static const int A2[] = {A_REPLY, A_TALKGROUP, A_CLEAR}; buttons(L2, A2, 3); }
    softkeys("Reply", add ? "Add" : "", "Clear", "<x");
}

static void draw_talkgroup(void)
{
    t48_surface *s = U.s;
    const t48_theme *t = th();
    int big = U.big, m = big ? 24 : 8;
    if (m17()) {
        /* M17: a destination from the contacts; callsigns are not typed on a keypad */
        list_screen("Contact", "Who to call: choose one", 0);
        static const char *L1[] = {"Module", "Set"};
        static const int A1[] = {A_MODULE, A_SET};
        buttons(L1, A1, 2);
        softkeys("Module", "", "Set", "<x");
        return;
    }
    if (node_mode()) {
        /* EchoLink, AllStarLink: a node from the contacts; choosing one connects to it */
        list_screen("Node", "Who to connect to: choose one", 0);
        static const char *L2[] = {"Connect"};
        static const int A2[] = {A_SET};
        buttons(L2, A2, 1);
        softkeys("", "", "Connect", "<x");
        return;
    }
    header(U.entry_private ? "Private call" : "Talkgroup", "Type a number, or choose one", t->head, t->on_head, t->on_head_dim, 0, 1);
    int y = t48_ui_head_h() + (big ? 16 : 6);
    char b[48];
    if (U.entry[0]) {
        snprintf(b, sizeof b, "%s", U.entry);
        t48_text(s, m, y, big ? &t48_font_huge : &t48_font_big, t->text, b);
        y += (big ? t48_font_huge.height : t48_font_big.height) + 8;
        snprintf(b, sizeof b, "%s %s", U.entry_private ? "Private call to DMR ID" : "Talkgroup", U.entry);
        t48_text(s, m, y, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->dim, b);
        y += 30;
        t48_text(s, m, y, F(T48_FACE_SMALL, T48_FACE_SMALL), t->dim, "#  set     *  group or private     X  delete");
    } else {
        U.nhits = 0;
        list_screen(U.entry_private ? "Private call" : "Talkgroup", "Type a number, or choose one", 0);
    }
    static const char *L[] = {"Group or private", "Set"};
    static const int A[] = {A_KIND, A_SET};
    buttons(L, A, 2);
    softkeys(U.entry_private ? "Group" : "Private", "", "Set", "<x");
}

static void menu_rows(void)
{
    char b[48];
    U.nrows = 0;
    struct row *r;
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Transmit"); r->value = 1;
    snprintf(r->sub, sizeof r->sub, "%s", U.tx_enabled ? "On: Mute keys the radio" : "Off: listen only");
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Volume"); r->value = 2;
    snprintf(r->sub, sizeof r->sub, "Left and right");
    if (rf()) {
        r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Power"); r->value = 20;
        snprintf(r->sub, sizeof r->sub, "%s: left and right", U.rf.power[0] ? U.rf.power : "?");
        r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Squelch"); r->value = 21;
        snprintf(r->sub, sizeof r->sub, "%d: left and right", U.rf.squelch);
        r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Monitor"); r->value = 22;
        snprintf(r->sub, sizeof r->sub, "%s: OK to change", U.rf.monitor ? "On, squelch open" : "Off");
    } else {
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Servers"); r->value = 3;
    snprintf(r->sub, sizeof r->sub, "%s", U.server_name);
    }
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Last heard"); r->value = 4;
    snprintf(b, sizeof b, "%d call%s", U.ncalls, U.ncalls == 1 ? "" : "s");
    snprintf(r->sub, sizeof r->sub, "%s", b);
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Reconnect"); r->value = 5;
    snprintf(r->sub, sizeof r->sub, "%s", rf() ? "Link to the radio again" : "Log in to the server again");
    if (el() && !strcmp(U.link, "up")) {
        r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Disconnect"); r->value = 8;
        snprintf(r->sub, sizeof r->sub, "End the QSO with %s and wait for calls", U.callsign);
    }
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Vocoder"); r->value = 6;
    if (rf()) snprintf(r->sub, sizeof r->sub, "The radio's own: DMR through it, and FM where it links FM");
    else if (m17()) snprintf(r->sub, sizeof r->sub, "Codec2, in software");
    else if (el()) snprintf(r->sub, sizeof r->sub, "GSM, in software");
    else if (as()) snprintf(r->sub, sizeof r->sub, "G.711: none needed");
    else if (ysf() && !strcmp(U.vocoder, "ready")) snprintf(r->sub, sizeof r->sub, "Ready: AMBE+2, as DMR");
    else if (ds() && !strcmp(U.vocoder, "ready")) snprintf(r->sub, sizeof r->sub, "Ready: at D-STAR's rate");
    else if (sdr()) snprintf(r->sub, sizeof r->sub, "None needed: the receiver demodulates");
    else snprintf(r->sub, sizeof r->sub, "%s", !strcmp(U.vocoder, "ready") ? "Ready" : !strcmp(U.vocoder, "starting") ? "Starting" : "None found: plug in a DVstick");
    /* a memory changed on the fly (a talkgroup, a module): written over it only when asked */
    if (U.has_memory && U.modified) {
        r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Save to channel %d", U.mem_number); r->value = 7;
        snprintf(r->sub, sizeof r->sub, "Keep this %s in %s", sdr() ? "frequency and mode" : m17() ? "module and destination" : ysf() ? "reflector" : ds() ? "module" : node_mode() ? "node" : "talkgroup and slot", U.mem_name);
    }
}

/* M17: the reflector's modules, the one in use marked */
static void module_rows(void)
{
    const char *opts = U.modules[0] ? U.modules : "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    U.nrows = 0;
    for (int i = 0; opts[i] && U.nrows < LISTMAX; i++) {
        struct row *r = &U.rows[U.nrows++];
        memset(r, 0, sizeof *r);
        snprintf(r->id, sizeof r->id, "%c", opts[i]);
        snprintf(r->title, sizeof r->title, "Module %c", opts[i]);
        if (U.module[0] == opts[i]) { snprintf(r->right, sizeof r->right, "%s", !strcmp(U.link, "up") ? "Linked" : "In use"); r->lamp = T48_UI_GO; }
    }
}

static void draw_module(void)
{
    char what[64];
    module_rows();
    snprintf(what, sizeof what, "%s: OK connects on it", U.server_name);
    list_screen("Module", what, 0);
    if (ds()) {   /* UR comes with the channel: no contacts to choose */
        static const char *L1[] = {"Connect"};
        static const int A1[] = {A_USE};
        buttons(L1, A1, 1);
        softkeys("", "", "Connect", "<x");
        return;
    }
    static const char *L[] = {"Contact", "Connect"};
    static const int A[] = {A_CONTACT, A_USE};
    buttons(L, A, 2);
    softkeys("Contact", "", "Connect", "<x");
}

static void draw_menu(void)
{
    t48_surface *s = U.s;
    menu_rows();
    list_screen("Menu", "", 0);
    /* the controls on the right of their rows */
    int big = U.big, y = t48_ui_head_h() + (big ? 8 : 4), rh = big ? 64 : 34, m = big ? 16 : 4;
    int first = list_first();
    for (int i = first; i < U.nrows; i++) {
        int ry = y + (i - first) * (rh + (big ? 6 : 2));
        if (ry + rh > s->h) break;
        if (U.rows[i].value == 1) t48_ui_switch(s, s->w - m - (big ? 18 : 8), ry + (rh - (big ? 30 : 22)) / 2, big ? 30 : 22, U.tx_enabled, i == U.sel);
        if (U.rows[i].value == 2) {
            uint32_t ink = i == U.sel ? th()->on_sel : th()->text, off = i == U.sel ? th()->on_sel_dim : th()->faint;
            const t48_font *f = &t48_font_head;
            int bars = VOLUME_MAX, bw = big ? 9 : 5, gap = big ? 4 : 2, bh = big ? 22 : 14;
            int x = s->w - m - (big ? 18 : 8) - t48_text_width(f, "+");
            t48_text(s, x, ry + (rh - f->height) / 2, f, ink, "+");
            x -= (big ? 18 : 10) + bars * (bw + gap);
            for (int b = 0; b < bars; b++)
                t48_fill(s, x + b * (bw + gap), ry + (rh - bh) / 2, bw, bh, b < U.volume ? th()->accent : off);
            x -= (big ? 18 : 10) + t48_text_width(f, "-");
            t48_text(s, x, ry + (rh - f->height) / 2, f, ink, "-");
        }
    }
    softkeys("", "", "OK", "<x");
}

/* The lamps: while transmitting the message lamp (red, top right) is on and
 * Mute flashes; while a call is heard the Headset key is green, as the
 * message lamp is red only. */
enum { L_OFF, L_RX, L_KEYING, L_TX };
static void lamps(void)
{
    int want = !strcmp(U.ptt, "tx") ? L_TX : !strcmp(U.ptt, "keying") ? L_KEYING : active_call() ? L_RX : L_OFF;
    if (want == U.lamps) return;
    U.lamps = want;
    t48_lamp(T48_LAMP_MESSAGE, want == L_TX || want == L_KEYING ? 255 : 0);
    t48_lamp(T48_LAMP_HEADSET, want == L_RX ? 255 : 0);
    if (want == L_TX || want == L_KEYING) {
        uint16_t ms = want == L_TX ? 250 : 100;   /* on and off, faster while keying */
        struct t48_lamp_key seq[4] = {{0, 255, 0}, {ms, 255, 0}, {0, 0, 0}, {ms, 0, 0}};
        t48_lamp_pattern(1u << T48_LAMP_MUTE, seq, 4, T48_LAMP_LOOP);
    } else {
        t48_lamp(T48_LAMP_MUTE, 0);
    }
}

static void draw(void)
{
    t48_surface *s = U.s;
    U.nhits = 0;
    t48_ui_clear(s, th()->bg);
    if (!U.hello) {
        header("RadioHead", "Starting", th()->head, th()->on_head, th()->on_head_dim, 0, 0);
    } else if (U.sc == SC_MAIN) {
        struct call *k = active_call();
        if (transmitting()) draw_main_tx();
        else if (k) draw_main_rx(k);
        else draw_main_idle();
        if (U.entry[0]) {
            char b[32];
            snprintf(b, sizeof b, "Channel %s", U.entry);
            int w = t48_ui_notice_width(b);
            t48_ui_notice(s, (s->w - w) / 2, s->h / 2, b, T48_UI_PLAIN);
        }
    } else if (U.sc == SC_SERVERS && sdr()) {
        list_screen("Receivers", "Yours, then the public list by distance", 0);
        static const char *L[] = {"Refresh", "Use"};
        static const int A[] = {A_REFRESH, A_USE};
        buttons(L, A, 2);
        softkeys("Refresh", "", "Use", "<x");
    } else if (U.sc == SC_SERVERS) {
        list_screen("Servers", mode_label(), 0);
        static const char *L[] = {"Use"};
        static const int A[] = {A_USE};
        buttons(L, A, 1);
        softkeys("Use", "", "", "<x");
    } else if (U.sc == SC_MEMORIES) {
        char what[64];
        if (U.zones && U.zone[0]) snprintf(what, sizeof what, "Zone  -  %s", U.zone);   /* every mode's */
        else if (U.zones) snprintf(what, sizeof what, "%s  -  All channels", mode_short());
        else snprintf(what, sizeof what, "%s", mode_short());
        list_screen("Channels", what, 0);
        static const char *L[] = {"Use", "Zones"};
        static const int A[] = {A_USE, A_ZONE};
        buttons(L, A, U.zones ? 2 : 1);
        softkeys("Use", U.zones ? "Zones" : "", "", "<x");
    } else if (U.sc == SC_ZONES) {
        list_screen("Zones", "Pick the channels to show", 0);
        static const char *L[] = {"Use"};
        static const int A[] = {A_USE};
        buttons(L, A, 1);
        softkeys("Use", "", "", "<x");
    } else if (U.sc == SC_SETUPS) {
        list_screen("Mode", "Radios and modes", 0);
        softkeys("Use", "", "", "<x");
    } else if (U.sc == SC_LASTHEARD) {
        draw_lastheard();
    } else if (U.sc == SC_TALKGROUP) {
        draw_talkgroup();
    } else if (U.sc == SC_MODULE) {
        draw_module();
    } else if (U.sc == SC_MENU) {
        draw_menu();
    } else if (U.sc == SC_WATERFALL) {
        draw_sdr_waterfall();
    } else if (U.sc == SC_BANDS) {
        list_screen("Bands", "Where to tune", 0);
        static const char *L[] = {"Tune"};
        static const int A[] = {A_USE};
        buttons(L, A, 1);
        softkeys("Tune", "", "", "<x");
    } else if (U.sc == SC_FREQ) {
        t48_kbd_draw(&U.kbd, s);
    }
    toast_draw();
    if (U.flipping) U.s = t48_flip();
    else t48_damage_all();
    lamps();
}

static void redraw(void)
{
    if (U.draw_pending) return;
    U.draw_pending = 1;
    t48_timer(T_DRAW, 15, 0);
}

/* ---------- acting ---------- */

static void go(enum screen sc)
{
    U.sc = sc;
    U.sel = 0;
    U.nrows = 0;
    U.entry[0] = 0;
    if (sc == SC_SERVERS) req_list("servers");
    if (sc == SC_MEMORIES) req_list("memories");
    if (sc == SC_TALKGROUP) { req_list("contacts"); U.entry_private = !strcmp(U.kind, "private"); }
    U.last_digit = 0;
    if (sc == SC_MODULE) {   /* starting on the module in use */
        module_rows();
        for (int i = 0; i < U.nrows; i++) if (U.module[0] == U.rows[i].id[0]) U.sel = i;
    }
    if (sc == SC_SETUPS) req_list("setups");
    if (sc == SC_ZONES) req_list("zones");
    if (sc == SC_BANDS) { sdr_bands_rows(); for (int i = 0; i < U.nrows; i++) if (U.rows[i].value == U.t.band) U.sel = i; }
    U.soft_page = 0;
}

/* can a call's caller be added to the contacts */
static int can_add(const struct call *k)
{
    return k && k->caller_mode[0] && !k->caller_contact && (k->caller_id || k->caller_call[0]);
}

/* the caller of a call heard into its mode's contacts, saved in the code plug */
static void add_contact(struct call *k)
{
    if (!k || !k->caller_mode[0]) return;
    if (k->caller_contact) { toast("Already a contact"); return; }
    REQ("add_contact");
    jw_kstr(&w_, "mode", k->caller_mode);
    if (k->caller_id) jw_kint(&w_, "dmr_id", k->caller_id);
    else jw_kstr(&w_, "callsign", k->caller_call);
    if (k->caller_name[0]) jw_kstr(&w_, "name", k->caller_name);
    SEND();
    /* every call from them is now a contact's; a refusal says why instead */
    for (int i = 0; i < U.ncalls; i++) {
        struct call *x = &U.calls[i];
        if (!strcmp(x->caller_mode, k->caller_mode) && x->caller_id == k->caller_id && !strcmp(x->caller_call, k->caller_call)) x->caller_contact = 1;
    }
    toast("Added to contacts");
}

static void reply_to(struct call *k)
{
    if (k && (ysf() || ds())) {   /* a reflector module is one room: a reply is just talking */
        toast("Hold Mute to talk");
        U.sc = SC_MAIN;
        return;
    }
    if (k && k->reply_call[0]) {
        req_set_callsign(k->reply_call);
        toast("Destination set: hold Mute to talk");
        U.sc = SC_MAIN;
        return;
    }
    if (!k || !k->reply_id) return;
    req_set_contact(k->reply_kind[0] ? k->reply_kind : "group", k->reply_id, k->reply_slot);
    toast(!strcmp(k->reply_kind, "private") ? "Private call set: hold Mute to talk" : "Talkgroup set: hold Mute to talk");
    U.sc = SC_MAIN;
}

static void use_row(int i)
{
    if (i < 0 || i >= U.nrows) return;
    struct row *r = &U.rows[i];
    switch (U.sc) {
    case SC_SERVERS: req_set_server(r->id); go(SC_MAIN); break;
    case SC_MEMORIES: req_recall(r->value); go(SC_MAIN); break;
    case SC_ZONES: req_zone_to(r->value); go(U.zones_back); break;
    case SC_TALKGROUP:
        if (!strcmp(r->mode, "m17") || !strcmp(r->mode, "echolink") || !strcmp(r->mode, "allstar")) {
            req_set_callsign(r->id);
            if (node_mode() && strcmp(r->id, U.callsign)) {
                char b[48];
                snprintf(b, sizeof b, "%s: connecting", r->id);
                toast(b);
            }
        }
        else req_set_contact(r->id, (unsigned)r->value, 0);
        go(SC_MAIN);
        break;
    case SC_SETUPS:
        if (!r->value) { toast(r->sub[0] ? r->sub : "Not available"); break; }
        req_select(r->id, r->mode);
        go(SC_MAIN);
        break;
    case SC_MODULE:
        if (U.module[0] != r->id[0]) {
            char b[40];
            req_set_module(r->id);
            snprintf(b, sizeof b, "Module %s: connecting", r->id);
            toast(b);
        }
        go(SC_MAIN);
        break;
    case SC_LASTHEARD: break;
    case SC_BANDS: req_tune_ll("band", r->value); go(SC_MAIN); break;
    case SC_MENU:
        if (r->value == 1) { U.tx_enabled = !U.tx_enabled; save_conf(); req_tx_enable(U.tx_enabled); }
        else if (r->value == 3) go(SC_SERVERS);
        else if (r->value == 4) { go(SC_LASTHEARD); }
        else if (r->value == 5) { req_function("reconnect"); toast("Reconnecting"); }
        else if (r->value == 8) { req_function("disconnect"); toast("Disconnected"); go(SC_MAIN); }
        else if (r->value == 7) { req_save(); toast("Saved to the channel"); go(SC_MAIN); }
        else if (r->value == 22) req_set_bool("monitor", !U.rf.monitor);
        break;
    default: break;
    }
}

static void act(int a)
{
    if (a == A_SDR_FREQ) { kbd_from = SC_MAIN; sdr_open_kbd(); U.sc = SC_FREQ; return; }
    switch (a) {
    case A_MEMORY: go(SC_MEMORIES); break;
    case A_MODE: go(SC_SETUPS); break;
    case A_WATERFALL: go(SC_WATERFALL); break;
    case A_REFRESH: req_list_refresh("servers"); toast("Fetching the receiver list"); break;
    case A_RF_ZONE: req_set_num("zone", 1); break;
    case A_TALKGROUP: if (rf() && !rf_dmr()) { req_set_bool("monitor", !U.rf.monitor); break; } go(sdr() ? SC_BANDS : m17() || ds() ? SC_MODULE : ysf() ? SC_SERVERS : SC_TALKGROUP); break;
    case A_MODULE: go(SC_MODULE); break;
    case A_CONTACT: go(SC_TALKGROUP); break;
    case A_LASTHEARD: go(SC_LASTHEARD); break;
    case A_MENU: go(SC_MENU); break;
    case A_SERVERS: go(SC_SERVERS); break;
    case A_BACK: go(U.sc == SC_ZONES ? U.zones_back : SC_MAIN); break;
    case A_REPLY: reply_to(U.sc == SC_LASTHEARD && U.sel < U.ncalls ? &U.calls[U.sel] : active_call()); break;
    case A_USE: use_row(U.sel); break;
    case A_KIND: U.entry_private = !U.entry_private; break;
    case A_SET:
        if (U.entry[0]) { req_set_contact(U.entry_private ? "private" : "group", (unsigned)strtoul(U.entry, NULL, 10), 0); go(SC_MAIN); }
        else use_row(U.sel);
        break;
    case A_ZONE: if (U.sc == SC_MEMORIES && U.zones) { U.zones_back = SC_MEMORIES; go(SC_ZONES); } break;
    case A_ZONES: if (U.zones) { U.zones_back = SC_MAIN; go(SC_ZONES); } break;
    case A_ADD_CONTACT: if (U.sc == SC_LASTHEARD && U.sel < U.ncalls) add_contact(&U.calls[U.sel]); break;
    case A_CLEAR: U.ncalls = 0; U.since_ms = t48_now_ms(); U.sel = 0; break;
    default:
        if (a >= A_ROW) {
            int i = a - A_ROW;
            if (U.sc == SC_LASTHEARD) { U.sel = i; break; }
            U.sel = i;
            use_row(i);
        }
    }
}

static void ptt(int down)
{
    if (down && !U.ptt_held) {
        U.ptt_held = 1;
        req_ptt("down");
        t48_timer(T_HEARTBEAT, HEARTBEAT_MS, 1);
    } else if (!down && U.ptt_held) {
        U.ptt_held = 0;
        t48_timer(T_HEARTBEAT, 0, 0);
        req_ptt("up");
    }
}

static int key(int code, int down)
{
    /* the phone keys: PTT and where the sound goes */
    if (code == T48_KEY_MUTE) { ptt(down); return 0; }
    if (code == T48_KEY_HOOK) { req_route(down ? "handset" : "speaker"); return 0; }
    if (code == T48_KEY_SPEAKER && down) { req_route("speaker"); return 0; }
    if (code == T48_KEY_HEADSET && down) { req_route(strcmp(U.route, "headset") ? "headset" : "speaker"); return 0; }
    /* the volume keys: the app's own volume (level 10), on every screen */
    if ((code == T48_KEY_VOLUP || code == T48_KEY_VOLDOWN) && down) {
        int v = U.volume + (code == T48_KEY_VOLUP ? 1 : -1);
        char b[24];
        if (v < 0) v = 0;
        if (v > VOLUME_MAX) v = VOLUME_MAX;
        U.volume = v;
        req_volume(v);
        snprintf(b, sizeof b, "Volume %d", v);
        toast(b);
        return 0;
    }
    int soft = code >= T48_KEY_SOFT1 && code <= T48_KEY_SOFT4 ? code - T48_KEY_SOFT1 : -1;
    /* an SDR receiver: the frequency keyboard, the waterfall screen, and tuning on the main screen */
    if (U.sc == SC_FREQ) { sdr_kbd(t48_kbd_key(&U.kbd, code, down), kbd_from); return 0; }
    if (U.sc == SC_WATERFALL && sdr_wf_key(code, down, soft)) return 0;
    if (U.sc == SC_MAIN && sdr() && !U.entry[0] && (code == T48_KEY_LEFT || code == T48_KEY_RIGHT)) { sdr_tune_key(code, down); return 0; }
    if (!down) return 0;
    if (transmitting()) return 0;   /* nothing else while talking */

    if (U.sc == SC_MAIN && rf()) {
        /* the radiohead: a channel number, or a frequency with * as its point, then #; up and down step its channels,
         * left and right its zones */
        if ((code >= '0' && code <= '9') || (code == '*' && U.entry[0] && !strchr(U.entry, '.'))) {
            size_t n = strlen(U.entry);
            if (n < sizeof U.entry - 1) { U.entry[n] = code == '*' ? '.' : (char)code; U.entry[n + 1] = 0; }
            return 0;
        }
        if (U.entry[0]) {
            if (code == '#' || code == T48_KEY_OK) {
                if (strchr(U.entry, '.')) req_set_num("frequency", llround(atof(U.entry) * 1e6));
                else req_recall(atoi(U.entry));
                U.entry[0] = 0;
            } else if (code == T48_KEY_BACK) U.entry[strlen(U.entry) - 1] = 0;
            return 0;
        }
        static const int sk[4] = {A_RF_ZONE, A_MODE, A_TALKGROUP, A_MENU};
        if (soft >= 0) { act(sk[soft]); return 0; }
        if (code == T48_KEY_UP) req_step(-1);
        else if (code == T48_KEY_DOWN) req_step(1);
        else if (code == T48_KEY_LEFT) req_set_num("zone", -1);
        else if (code == T48_KEY_RIGHT) req_set_num("zone", 1);
        else if (code == T48_KEY_OK && active_call()) reply_to(active_call());
        else if (code == T48_KEY_OK && rf_dmr()) go(SC_TALKGROUP);
        else if (code == T48_KEY_BACK) return 1;
        return 0;
    }
    if (U.sc == SC_MAIN) {
        if (code >= '0' && code <= '9') {
            size_t n = strlen(U.entry);
            if (n < 3) { U.entry[n] = (char)code; U.entry[n + 1] = 0; }
            return 0;
        }
        if (U.entry[0]) {
            if (code == '#' || code == T48_KEY_OK) { req_recall(atoi(U.entry)); U.entry[0] = 0; }
            else if (code == T48_KEY_BACK) U.entry[strlen(U.entry) - 1] = 0;
            return 0;
        }
        static const int sk[4] = {A_MEMORY, A_MODE, A_TALKGROUP, A_MENU};
        if (soft >= 0) { act(sk[soft]); return 0; }
        if (code == T48_KEY_UP) req_step(-1);
        else if (code == T48_KEY_DOWN) req_step(1);
        else if (code == '#' && sdr()) sdr_step_next();
        else if ((code == T48_KEY_LEFT || code == T48_KEY_RIGHT) && U.zones) req_zone_select(code == T48_KEY_RIGHT ? 1 : -1);
        else if (code == T48_KEY_RIGHT) go(SC_SERVERS);
        else if (code == T48_KEY_OK && sdr()) go(SC_WATERFALL);   /* into the receiver; the memories are a soft key away */
        else if (code == T48_KEY_OK && active_call()) reply_to(active_call());
        else if (code == T48_KEY_OK) go(SC_MEMORIES);
        else if (code == T48_KEY_BACK) return 1;
        return 0;
    }
    if (U.sc == SC_SERVERS && sdr() && soft == 0) { act(A_REFRESH); return 0; }
    if (U.sc == SC_TALKGROUP && by_call() && (code == T48_KEY_OK || soft == 2)) { use_row(U.sel); return 0; }
    if (U.sc == SC_TALKGROUP && m17() && soft == 0) { go(SC_MODULE); return 0; }
    if (U.sc == SC_MODULE) {
        /* a letter typed as on a phone: each press of a key steps through its letters */
        static const char *const keys[10] = {"", "", "ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ"};
        if (code >= '2' && code <= '9') {
            /* the first press is the key's first letter; the same key again, the next */
            const char *g = keys[code - '0'], *at = U.last_digit == code && U.sel < U.nrows ? strchr(g, U.rows[U.sel].id[0]) : NULL;
            U.last_digit = code;
            for (int tries = 0; tries < 4; tries++) {
                char want = at && at[1] ? at[1] : g[0];
                for (int i = 0; i < U.nrows; i++) if (U.rows[i].id[0] == want) { U.sel = i; return 0; }
                at = strchr(g, want);   /* a letter the reflector has not got: the next */
            }
            return 0;
        }
        U.last_digit = 0;
        if (code == T48_KEY_LEFT && U.sel > 0) { U.sel--; return 0; }
        if (code == T48_KEY_RIGHT && U.sel + 1 < U.nrows) { U.sel++; return 0; }
        if (soft == 0 && !ds()) { go(SC_TALKGROUP); return 0; }
    }
    if (U.sc == SC_TALKGROUP && !by_call()) {
        if (code >= '0' && code <= '9') {
            size_t n = strlen(U.entry);
            if (n < 8) { U.entry[n] = (char)code; U.entry[n + 1] = 0; }
            return 0;
        }
        if (code == '*' || soft == 0) { U.entry_private = !U.entry_private; return 0; }
        if (code == '#' || code == T48_KEY_OK || soft == 2) { act(A_SET); return 0; }
        if (code == T48_KEY_BACK && U.entry[0]) { U.entry[strlen(U.entry) - 1] = 0; return 0; }
    }
    int count = U.sc == SC_LASTHEARD ? U.ncalls : U.nrows;
    if (code == T48_KEY_UP && U.sel > 0) U.sel--;
    else if (code == T48_KEY_DOWN && U.sel + 1 < count) U.sel++;
    else if (U.sc == SC_MENU && (code == T48_KEY_LEFT || code == T48_KEY_RIGHT) && U.sel < U.nrows &&
             (U.rows[U.sel].value == 20 || U.rows[U.sel].value == 21))
        req_set_num(U.rows[U.sel].value == 20 ? "power" : "squelch", code == T48_KEY_RIGHT ? 1 : -1);
    else if (U.sc == SC_MENU && (code == T48_KEY_LEFT || code == T48_KEY_RIGHT) && U.sel < U.nrows && U.rows[U.sel].value == 2) {
        int v = U.volume + (code == T48_KEY_RIGHT ? 1 : -1);
        if (v >= 0 && v <= VOLUME_MAX) { U.volume = v; req_volume(v); }
    } else if (code == T48_KEY_BACK || soft == 3) go(U.sc == SC_ZONES ? U.zones_back : SC_MAIN);
    else if (U.sc == SC_LASTHEARD && (code == T48_KEY_OK || soft == 0)) act(A_REPLY);
    else if (U.sc == SC_LASTHEARD && soft == 2) act(A_CLEAR);
    else if (U.sc == SC_MEMORIES && U.zones && soft == 1) act(A_ZONE);
    else if (U.sc == SC_MEMORIES && U.zones && code == T48_KEY_RIGHT) req_zone(1);
    else if (U.sc == SC_MEMORIES && U.zones && code == T48_KEY_LEFT) req_zone(-1);
    else if (U.sc == SC_LASTHEARD && soft == 1) { if (U.sel < U.ncalls && can_add(&U.calls[U.sel])) act(A_ADD_CONTACT); }
    else if (code == T48_KEY_OK || soft == 0 || soft == 2) use_row(U.sel);
    return 0;
}

void ui_route_changed(const char *route) { snprintf(U.route, sizeof U.route, "%s", route); }

void ui_start(int svc_fd, const char *data_dir)
{
    memset(&U, 0, sizeof U);
    ipc_init(&U.svc, svc_fd);
    U.s = t48_flip_start();
    U.flipping = U.s != NULL;
    if (!U.s) U.s = t48_screen();
    U.big = U.s->h >= 400;
    U.lamps = -1;
    t48_ui_small(!U.big);
    snprintf(U.conf, sizeof U.conf, "%s/ui.conf", data_dir);
    U.tx_enabled = load_conf_tx();
    snprintf(U.route, sizeof U.route, "speaker");
    snprintf(U.ptt, sizeof U.ptt, "idle");
    U.since_ms = t48_now_ms();
    t48_watch_fd(svc_fd, UI_FD_SVC);
    t48_timer(T_CLOCK, 1000, 1);
    t48_kbd_keys_only = !t48_has_touch();
    {
        REQ("hello");
        jw_key(&w_, "versions"); jw_arr(&w_); jw_int(&w_, 1); jw_arr_end(&w_);
        SEND();
    }
    draw();
}

void ui_stop(void)
{
    if (U.ptt_held) ptt(0);
    t48_lamps_release(0xF);
}

int ui_event(const t48_event *ev)
{
    switch (ev->type) {
    case T48_EV_FD:
        if (ev->id == UI_FD_SVC) {
            size_t len;
            char *m;
            if (ipc_read(&U.svc) < 0) { fprintf(stderr, "radiohead: the service has gone\n"); return 1; }
            while ((m = ipc_next(&U.svc, &len))) svc_message(m, len);
            redraw();
        }
        return 0;
    case T48_EV_KEY: {
        int r = key(ev->key, ev->state);
        redraw();
        return r;
    }
    case T48_EV_TOUCH:
        if (U.sc == SC_FREQ) { sdr_kbd(t48_kbd_touch(&U.kbd, ev->state, ev->x, ev->y), kbd_from); redraw(); return 0; }
        if (U.sc == SC_WATERFALL) { sdr_touch(ev->state, ev->x, ev->y); redraw(); return 0; }
        if (ev->state == T48_TOUCH_UP && !transmitting()) {
            if (U.draw_pending) { U.draw_pending = 0; t48_timer(T_DRAW, 0, 0); draw(); }   /* touch what is meant to be there */
            for (int i = 0; i < U.nhits; i++)
                if (ev->x >= U.hits[i].x && ev->x < U.hits[i].x + U.hits[i].w && ev->y >= U.hits[i].y && ev->y < U.hits[i].y + U.hits[i].h) {
                    act(U.hits[i].act);
                    break;
                }
            redraw();
        }
        return 0;
    case T48_EV_TIMER:
        if (ev->id == T_HEARTBEAT && U.ptt_held) req_ptt("hold");
        if (ev->id == T_TOAST) U.toast[0] = 0;
        if (ev->id == T_SDR) {
            /* a key held, the keyboard's cursor, new spectrum rows on screen */
            sdr_hold_tick();
            if (U.sc == SC_FREQ && t48_kbd_tick(&U.kbd) == T48_KBD_REDRAW) redraw();
            if (U.sp && U.sp->serial != U.sp_seen && (U.sc == SC_MAIN || U.sc == SC_WATERFALL)) redraw();
            return 0;
        }
        if (ev->id == T_DRAW) { U.draw_pending = 0; draw(); }
        else if (ev->id != T_HEARTBEAT) redraw();
        return 0;
    case T48_EV_PAUSE:
        if (U.ptt_held) ptt(0);
        host_pause();
        t48_paused();
        return 0;
    case T48_EV_RESUME:
        host_resume();
        if (strcmp(U.route, "speaker") && t48_phone_keys())
            t48_audio_route(!strcmp(U.route, "handset") ? T48_ROUTE_HANDSET : T48_ROUTE_HEADSET);
        U.lamps = -1;   /* the phone took them back while we were away */
        draw();
        return 0;
    case T48_EV_THEME:
        redraw();
        return 0;
    }
    return 0;
}
