// SPDX-License-Identifier: AGPL-3.0-or-later
/* ui: the Radio app's screens. See ui.h.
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ipc.h"
#include "jw.h"
#include "ui.h"

#define T_CLOCK 0                  /* timers */
#define T_HEARTBEAT 1
#define T_TOAST 2
#define T_DRAW 3                   /* draws are put together: one picture for a burst of messages */
#define HEARTBEAT_MS 200
#define CALLS 50
#define LISTMAX 100
#define VOLUME_MAX 15        /* the phone's own volume steps (T48_VOLUME_MAX) */

enum screen { SC_MAIN, SC_SERVERS, SC_MEMORIES, SC_LASTHEARD, SC_TALKGROUP, SC_MENU, SC_SETUPS, SC_MODULE };
enum action { A_NONE, A_MEMORY, A_MODE, A_TALKGROUP, A_LASTHEARD, A_MENU, A_REPLY, A_BACK, A_USE, A_SET, A_KIND, A_MODULE, A_CONTACT,
              A_CLEAR, A_SERVERS, A_ROW };

struct call {
    int id, active;
    char source[40], source_detail[40], destination[40], summary[64], detail[2][24];
    char reply_kind[10];
    unsigned reply_id;
    char reply_call[16];           /* M17, EchoLink */
    int reply_slot;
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

static void req_list(const char *src) { REQ("list"); jw_kstr(&w_, "source", src); jw_kint(&w_, "offset", 0); jw_kint(&w_, "count", LISTMAX); SEND(); }
static void req_ptt(const char *st) { REQ("ptt"); jw_kstr(&w_, "state", st); SEND(); }
static void req_recall(int n) { REQ("recall"); jw_kint(&w_, "number", n); SEND(); }
static void req_step(int d) { REQ("step"); jw_kint(&w_, "delta", d); SEND(); }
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
static int el(void) { return !strcmp(U.mode, "echolink"); }
static int as(void) { return !strcmp(U.mode, "allstar"); }
static int node_mode(void) { return el() || as(); }     /* a node, connected to: EchoLink, AllStarLink */
static int by_call(void) { return m17() || node_mode(); }   /* a destination chosen from callsign contacts */
static void req_set_module(const char *mod) { REQ("set"); jw_kint(&w_, "revision", U.revision); jw_kstr(&w_, "field", "module"); jw_kstr(&w_, "value", mod); SEND(); }
static void req_save(void) { REQ("save"); jw_kint(&w_, "revision", U.revision); SEND(); }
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
    U.tx_db = (int)jr_int_or(st, e, "tx_level_db", -90);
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
    int keep_sel = U.nrows > 0;
    U.nrows = 0;
    for (const char *v = t48_json_first(t48_json_get(m, e, "items"), e); v && U.nrows < LISTMAX; v = t48_json_next(v, e)) {
        struct row *r = &U.rows[U.nrows++];
        memset(r, 0, sizeof *r);
        if (!strcmp(src, "servers")) {
            char host[64] = "", link[12] = "", reason[48] = "";
            jr_str(v, e, "id", r->id, sizeof r->id);
            jr_str(v, e, "name", r->title, sizeof r->title);
            jr_str(v, e, "host", host, sizeof host);
            snprintf(r->sub, sizeof r->sub, "%s:%lld", host, jr_int_or(v, e, "port", 0));
            if (jr_bool_or(v, e, "active", 0)) {
                jr_str(v, e, "link", link, sizeof link);
                jr_str(t48_json_get(v, e, "link_reason"), e, "text", reason, sizeof reason);
                r->lamp = !strcmp(link, "up") ? T48_UI_GO : !strcmp(link, "connecting") ? T48_UI_LIT : T48_UI_STOP;
                snprintf(r->right, sizeof r->right, "%s", !strcmp(link, "up") ? "Linked" : !strcmp(link, "connecting") ? "Connecting" : reason[0] ? reason : "Not linked");
                if (!keep_sel) U.sel = U.nrows - 1;
            }
        } else if (!strcmp(src, "memories")) {
            r->value = (int)jr_int_or(v, e, "number", 0);
            char name[40] = "";
            jr_str(v, e, "name", name, sizeof name);
            snprintf(r->title, sizeof r->title, "%d  %s", r->value, name);
            jr_str(v, e, "detail", r->sub, sizeof r->sub);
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
    } else if (!strcmp(type, "form")) {
        read_form(m, e);
    } else if (!strcmp(type, "status")) {
        read_status(m, e);
        if (U.sc == SC_SERVERS) req_list("servers");
    } else if (!strcmp(type, "call")) {
        read_call(m, e);
    } else if (!strcmp(type, "items")) {
        read_items(m, e);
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

static const char *mode_label(void) { return m17() ? "M17 over IP" : ysf() ? "YSF over IP" : ds() ? "D-STAR over IP" : el() ? "EchoLink" : as() ? "AllStarLink" : "DMR over IP"; }
static const char *mode_short(void) { return m17() ? "M17" : ysf() ? "YSF" : ds() ? "D-STAR" : el() ? "EchoLink" : as() ? "AllStar" : "DMR"; }
/* the third key: what a call goes to. YSF has no destination: a reflector is a room, so it is the servers */
static const char *contact_word(void) { return m17() || ds() ? "Module" : ysf() ? "Reflector" : node_mode() ? "Node" : "Talkgroup"; }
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

static void draw_main_idle(void)
{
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

    /* the server */
    int y = hh + (big ? 16 : 6), rh = big ? 56 : 32;
    t48_ui_ink ink;
    t48_ui_row(s, big ? 24 : 6, y, s->w - (big ? 48 : 12), rh, !big, &ink);
    const t48_font *fs = F(T48_FACE_SMALL, T48_FACE_SMALL), *fb = F(T48_FACE_BOLD, T48_FACE_BOLD);
    int x = t48_text(s, m + (big ? 18 : 6), y + (rh - fs->height) / 2, fs, ink.dim, "Server");
    t48_text_fit(s, x + (big ? 34 : 10), y + (rh - fb->height) / 2, s->w / 2, fb, ink.text, U.server_name);
    int tw = row_tag_width(lw);
    row_tag(s->w - m - (big ? 44 : 22) - tw, y, rh, lw, lamp, ink.text);
    t48_ui_chevron(s, s->w - m - (big ? 22 : 12), y + rh / 2, big ? 7 : 5, 1, 2, ink.text);
    hit(24, y, s->w - 48, rh, A_SERVERS);

    /* the memory */
    y += rh + (big ? 16 : 8);
    char b[96];
    if (big) {
        if (U.has_memory) snprintf(b, sizeof b, "Memory %d%s", U.mem_number, U.modified ? ", changed" : "");
        else snprintf(b, sizeof b, "No memory");
        t48_text(s, m, y, fs, t->dim, b);
        y += fs->height + 4;
        t48_text_fit(s, m, y, s->w / 2, &t48_font_big, t->text, U.contact_name[0] && U.modified ? U.contact_name : U.has_memory ? U.mem_name : U.contact_name);
        if (m17()) snprintf(b, sizeof b, "To %s  -  Module %s  -  CAN %d", U.callsign, U.module, U.can);
        else if (ysf()) ysf_line(b, sizeof b);
        else if (ds()) snprintf(b, sizeof b, "To %s  -  Module %s", U.callsign, U.module);
        else if (node_mode()) snprintf(b, sizeof b, "Node %s", U.callsign);
        else snprintf(b, sizeof b, "%s %u  -  Slot %d", !strcmp(U.kind, "private") ? "Private call" : "Talkgroup", U.dmr_id, U.slot);
        t48_text(s, m, y + t48_font_big.height + 6, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->dim, b);
    } else {
        if (m17()) snprintf(b, sizeof b, "Memory %d%s  -  To %s  -  Module %s", U.mem_number, U.modified ? "*" : "", U.callsign, U.module);
        else if (node_mode()) snprintf(b, sizeof b, "Memory %d%s  -  Node %s", U.mem_number, U.modified ? "*" : "", U.callsign);
        else if (ysf()) { char l[32]; ysf_line(l, sizeof l); snprintf(b, sizeof b, "Memory %d%s  -  %s", U.mem_number, U.modified ? "*" : "", l); }
        else if (ds()) snprintf(b, sizeof b, "Memory %d%s  -  To %s  -  Module %s", U.mem_number, U.modified ? "*" : "", U.callsign, U.module);
        else snprintf(b, sizeof b, "Memory %d%s  -  %s %u  -  Slot %d", U.mem_number, U.modified ? "*" : "", !strcmp(U.kind, "private") ? "Private" : "TG",
                 U.dmr_id, U.slot);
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
    } else if (U.selected) {
        const char *hint = "Hold Mute to talk";
        if (big) t48_text_right(s, s->w - m, ty + 8, fs, t->dim, hint);
    }

    /* last heard */
    y = big ? 256 : 136;
    t48_fill(s, m, y, s->w - 2 * m, 1, t->line);
    y += big ? 10 : 6;
    if (big) { t48_text(s, m, y, fs, t->dim, "Last heard"); y += fs->height + 8; }
    int shown = 0, lh = big ? 32 : 24, max = big ? 2 : 2;
    for (int i = 0; i < U.ncalls && shown < max; i++) {
        struct call *k = &U.calls[i];
        const t48_font *fn = F(T48_FACE_NORMAL, T48_FACE_SMALL);
        t48_text(s, m, y, fn, t->dim, k->active ? "Now" : k->hhmm);
        t48_text_fit(s, m + (big ? 72 : 52), y, big ? 130 : 110, F(T48_FACE_BOLD, T48_FACE_BOLD), t->text, k->source);
        t48_text_fit(s, m + (big ? 210 : 170), y, big ? 290 : 160, fn, t->text, k->destination);
        long long len = (k->active ? t48_now_ms() : k->end_ms) - k->start_ms;
        mmss(b, sizeof b, len);
        t48_text_right(s, s->w - m, y, fn, t->text, b);
        y += lh;
        shown++;
    }
    if (!shown) t48_text(s, m, y, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->faint, "Nothing heard yet");

    const char *L[] = {"Memory", "Mode", contact_word(), "Last heard", "Menu"};
    static const int A[] = {A_MEMORY, A_MODE, A_TALKGROUP, A_LASTHEARD, A_MENU};
    buttons(L, A, 5);
    softkeys("Memory", "Mode", contact_word(), "Menu");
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

    const char *L[] = {"Reply", "Memory", "Mode", contact_word(), "Last heard", "Menu"};
    static const int A[] = {A_REPLY, A_MEMORY, A_MODE, A_TALKGROUP, A_LASTHEARD, A_MENU};
    buttons(L, A, 6);
    softkeys("Memory", "Mode", contact_word(), "Menu");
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
                 ysf() || ds() ? (U.has_memory ? U.mem_name : U.server_name) : U.contact_name);
    y += (big ? t48_font_big.height : t48_font_head.height) + 8;
    if (m17()) snprintf(b, sizeof b, "To %s  -  Module %s%s", U.callsign, U.module, U.can ? "  -  CAN set" : "");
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
    if (!U.nrows) t48_text_centre(s, s->w / 2, y + 20, F(T48_FACE_NORMAL, T48_FACE_SMALL), t->dim, "Nothing here");
}

static int list_first(void)
{
    int big = U.big, y = t48_ui_head_h() + (big ? 8 : 4), rh = big ? 64 : 34;
    int bottom = big ? U.s->h - 24 - 64 - 12 : U.s->h - T48_UI_BAR_H - 4;
    int fit = (bottom - y) / (rh + (big ? 6 : 2));
    return U.sel >= fit ? U.sel - fit + 1 : 0;
}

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
    int cx[5] = {m, big ? 120 : 52, big ? 252 : 150, big ? 456 : 0, big ? 656 : 0};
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
    const char *L[] = {"Reply", contact_word(), "Clear"};
    static const int A[] = {A_REPLY, A_TALKGROUP, A_CLEAR};
    buttons(L, A, 3);
    softkeys("Reply", "", "Clear", "<x");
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
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Servers"); r->value = 3;
    snprintf(r->sub, sizeof r->sub, "%s", U.server_name);
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Last heard"); r->value = 4;
    snprintf(b, sizeof b, "%d call%s", U.ncalls, U.ncalls == 1 ? "" : "s");
    snprintf(r->sub, sizeof r->sub, "%s", b);
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Reconnect"); r->value = 5;
    snprintf(r->sub, sizeof r->sub, "Log in to the server again");
    if (el() && !strcmp(U.link, "up")) {
        r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Disconnect"); r->value = 8;
        snprintf(r->sub, sizeof r->sub, "End the QSO with %s and wait for calls", U.callsign);
    }
    r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Vocoder"); r->value = 6;
    if (m17()) snprintf(r->sub, sizeof r->sub, "Codec2, in software");
    else if (el()) snprintf(r->sub, sizeof r->sub, "GSM, in software");
    else if (as()) snprintf(r->sub, sizeof r->sub, "G.711: none needed");
    else if (ysf() && !strcmp(U.vocoder, "ready")) snprintf(r->sub, sizeof r->sub, "Ready: AMBE+2, as DMR");
    else if (ds() && !strcmp(U.vocoder, "ready")) snprintf(r->sub, sizeof r->sub, "Ready: at D-STAR's rate");
    else snprintf(r->sub, sizeof r->sub, "%s", !strcmp(U.vocoder, "ready") ? "Ready" : !strcmp(U.vocoder, "starting") ? "Starting" : "None found: plug in a DVstick");
    /* a memory changed on the fly (a talkgroup, a module): written over it only when asked */
    if (U.has_memory && U.modified) {
        r = &U.rows[U.nrows++]; memset(r, 0, sizeof *r); snprintf(r->title, sizeof r->title, "Save to memory %d", U.mem_number); r->value = 7;
        snprintf(r->sub, sizeof r->sub, "Keep this %s in %s", m17() ? "module and destination" : ysf() ? "reflector" : ds() ? "module" : node_mode() ? "node" : "talkgroup and slot", U.mem_name);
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
        header("Radio", "Starting", th()->head, th()->on_head, th()->on_head_dim, 0, 0);
    } else if (U.sc == SC_MAIN) {
        struct call *k = active_call();
        if (transmitting()) draw_main_tx();
        else if (k) draw_main_rx(k);
        else draw_main_idle();
        if (U.entry[0]) {
            char b[32];
            snprintf(b, sizeof b, "Memory %s", U.entry);
            int w = t48_ui_notice_width(b);
            t48_ui_notice(s, (s->w - w) / 2, s->h / 2, b, T48_UI_PLAIN);
        }
    } else if (U.sc == SC_SERVERS) {
        list_screen("Servers", mode_label(), 0);
        static const char *L[] = {"Use"};
        static const int A[] = {A_USE};
        buttons(L, A, 1);
        softkeys("Use", "", "", "<x");
    } else if (U.sc == SC_MEMORIES) {
        list_screen("Memories", mode_short(), 0);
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
    case SC_MENU:
        if (r->value == 1) { U.tx_enabled = !U.tx_enabled; save_conf(); req_tx_enable(U.tx_enabled); }
        else if (r->value == 3) go(SC_SERVERS);
        else if (r->value == 4) { go(SC_LASTHEARD); }
        else if (r->value == 5) { req_function("reconnect"); toast("Reconnecting"); }
        else if (r->value == 8) { req_function("disconnect"); toast("Disconnected"); go(SC_MAIN); }
        else if (r->value == 7) { req_save(); toast("Saved to the memory"); go(SC_MAIN); }
        break;
    default: break;
    }
}

static void act(int a)
{
    switch (a) {
    case A_MEMORY: go(SC_MEMORIES); break;
    case A_MODE: go(SC_SETUPS); break;
    case A_TALKGROUP: go(m17() || ds() ? SC_MODULE : ysf() ? SC_SERVERS : SC_TALKGROUP); break;
    case A_MODULE: go(SC_MODULE); break;
    case A_CONTACT: go(SC_TALKGROUP); break;
    case A_LASTHEARD: go(SC_LASTHEARD); break;
    case A_MENU: go(SC_MENU); break;
    case A_SERVERS: go(SC_SERVERS); break;
    case A_BACK: go(SC_MAIN); break;
    case A_REPLY: reply_to(U.sc == SC_LASTHEARD && U.sel < U.ncalls ? &U.calls[U.sel] : active_call()); break;
    case A_USE: use_row(U.sel); break;
    case A_KIND: U.entry_private = !U.entry_private; break;
    case A_SET:
        if (U.entry[0]) { req_set_contact(U.entry_private ? "private" : "group", (unsigned)strtoul(U.entry, NULL, 10), 0); go(SC_MAIN); }
        else use_row(U.sel);
        break;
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
    if (!down) return 0;
    if (transmitting()) return 0;   /* nothing else while talking */

    int soft = code >= T48_KEY_SOFT1 && code <= T48_KEY_SOFT4 ? code - T48_KEY_SOFT1 : -1;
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
        else if (code == T48_KEY_RIGHT) go(SC_SERVERS);
        else if (code == T48_KEY_OK && active_call()) reply_to(active_call());
        else if (code == T48_KEY_OK) go(SC_MEMORIES);
        else if (code == T48_KEY_BACK) return 1;
        return 0;
    }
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
    else if (U.sc == SC_MENU && (code == T48_KEY_LEFT || code == T48_KEY_RIGHT) && U.sel < U.nrows && U.rows[U.sel].value == 2) {
        int v = U.volume + (code == T48_KEY_RIGHT ? 1 : -1);
        if (v >= 0 && v <= VOLUME_MAX) { U.volume = v; req_volume(v); }
    } else if (code == T48_KEY_BACK || soft == 3) go(SC_MAIN);
    else if (U.sc == SC_LASTHEARD && (code == T48_KEY_OK || soft == 0)) act(A_REPLY);
    else if (U.sc == SC_LASTHEARD && soft == 2) act(A_CLEAR);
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
            if (ipc_read(&U.svc) < 0) { fprintf(stderr, "radio: the service has gone\n"); return 1; }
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
