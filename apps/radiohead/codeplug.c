// SPDX-License-Identifier: AGPL-3.0-or-later
/* codeplug: read and write the code plug. See codeplug.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "codeplug.h"
#include "jw.h"
#include "allstar.h"
#include "echolink.h"
#include "m17.h"
#include "t48.h"

#define FORMAT "radio-codeplug"
#define VERSION 2                 /* the file's own: the top level */
#define DMR_VERSION 1             /* modes.dmr's */
#define M17_VERSION 1             /* modes.m17's */
#define YSF_VERSION 1             /* modes.ysf's */
#define YSF_PORT 42000            /* a YSF reflector's */
#define DS_VERSION 1              /* modes.dstar's */
#define DS_MESSAGE 20             /* D-STAR's slow data text */
#define SDR_VERSION 1             /* modes.sdr's */
#define EL_VERSION 1              /* modes.echolink's */
#define AS_VERSION 1              /* modes.allstar's */

/* the members this app reads and writes; any others are kept as they came */
static const char *const K_TOP[] = {"format", "version", "station", "settings", "devices", "servers", "modes", NULL};
static const char *const K_STATION[] = {"callsign", NULL};
static const char *const K_SETTINGS[] = {"tx_timeout", "tx_audio", "channel", "zone", "volume", "codecs", NULL};
/* the codecs settings.codecs can choose for, in the order of codec_use */
static const char *const cp_codec_names[CP_CODECS + 1] = {"dmr-ambe", "dstar-ambe", "codec2-3200", NULL};
static const char *const K_DEVICE[] = {"id", "name", "module", "server", "connection", NULL};
static const char *const K_CONN[] = {"type", "vid", "pid", "product", "host", "port", NULL};
static const char *const K_SERVER[] = {"id", "name", "module", "host", "port", "password", "options", "designator", "rtp_port",
                                       "peer_rtp_port", "login", "proxy_host", "proxy_port", "proxy_password", "auth", "iax_user",
                                       "token_url", "protocol", "url", NULL};
static const char *const K_MODES[] = {"dmr", "ysf", "dstar", "sdr", "m17", "echolink", "allstar", NULL};
static const char *const K_DMR[] = {"version", "radio_id", "id_lookup", "contacts", "channels", NULL};
static const char *const K_CONTACT[] = {"id", "name", "call", "number", NULL};
static const char *const K_CHANNEL[] = {"id", "number", "name", "server", "slot", "contact", NULL};
static const char *const K_YSF[] = {"version", "channels", NULL};
static const char *const K_YSF_CHANNEL[] = {"id", "number", "name", "server", "dg_id", NULL};
static const char *const K_DS[] = {"version", "message", "suffix", "channels", NULL};
static const char *const K_DS_CHANNEL[] = {"id", "number", "name", "server", "reflector_module", "ur", NULL};
static const char *const K_SDR[] = {"version", "directory", "channels", NULL};
static const char *const K_SDR_CHANNEL[] = {"id", "number", "name", "server", "frequency", "demod", "bandwidth", "span", NULL};
static const char *const K_M17[] = {"version", "contacts", "channels", NULL};
static const char *const K_M17_CONTACT[] = {"id", "name", "callsign", NULL};
static const char *const K_M17_CHANNEL[] = {"id", "number", "name", "server", "reflector_module", "can", "contact", NULL};
static const char *const K_EL[] = {"version", "name", "location", "accept_calls", "contacts", "channels", NULL};
static const char *const K_EL_CONTACT[] = {"id", "name", "callsign", "node", NULL};
static const char *const K_EL_CHANNEL[] = {"id", "number", "name", "server", "contact", NULL};
static const char *const K_AS[] = {"version", "client_id", "contacts", "channels", NULL};
static const char *const K_AS_CONTACT[] = {"id", "name", "node", "host", "port", NULL};
static const char *const K_AS_CHANNEL[] = {"id", "number", "name", "server", "contact", NULL};

static void copy(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src ? src : "");
}

static void add_contact(struct codeplug *cp, const char *id, const char *name, int kind, uint32_t dmr_id)
{
    if (cp->ncontacts >= CP_CONTACTS) return;
    struct cp_contact *c = &cp->contacts[cp->ncontacts++];
    memset(c, 0, sizeof *c);
    copy(c->id, sizeof c->id, id);
    copy(c->name, sizeof c->name, name);
    c->kind = kind;
    c->dmr_id = dmr_id;
}

static void add_memory(struct codeplug *cp, int number, const char *name, const char *contact, uint32_t tg, int slot)
{
    if (cp->nmemories >= CP_MEMORIES) return;
    struct cp_memory *m = &cp->memories[cp->nmemories++];
    memset(m, 0, sizeof *m);
    snprintf(m->id, sizeof m->id, "ch-%d", number);
    m->number = number;
    copy(m->name, sizeof m->name, name);
    copy(m->mode, sizeof m->mode, "dmr");
    copy(m->contact, sizeof m->contact, contact);
    m->kind = CP_GROUP;
    m->dmr_id = tg;
    m->slot = slot;
}

static void add_m17_contact(struct codeplug *cp, const char *id, const char *name, const char *callsign)
{
    if (cp->nm17_contacts >= CP_CONTACTS) return;
    struct cp_m17_contact *c = &cp->m17_contacts[cp->nm17_contacts++];
    memset(c, 0, sizeof *c);
    copy(c->id, sizeof c->id, id);
    copy(c->name, sizeof c->name, name);
    copy(c->callsign, sizeof c->callsign, callsign);
}

static void add_m17_memory(struct codeplug *cp, int number, const char *name, const char *server, char module, const char *contact,
                           const char *callsign)
{
    if (cp->nmemories >= CP_MEMORIES) return;
    struct cp_memory *m = &cp->memories[cp->nmemories++];
    memset(m, 0, sizeof *m);
    snprintf(m->id, sizeof m->id, "ch-%d", number);
    m->number = number;
    copy(m->name, sizeof m->name, name);
    copy(m->mode, sizeof m->mode, "m17");
    copy(m->server, sizeof m->server, server);
    copy(m->contact, sizeof m->contact, contact);
    copy(m->callsign, sizeof m->callsign, callsign);
    m->module = module;
}

static void add_el_contact(struct codeplug *cp, const char *id, const char *name, const char *callsign)
{
    if (cp->nel_contacts >= CP_CONTACTS) return;
    struct cp_el_contact *c = &cp->el_contacts[cp->nel_contacts++];
    memset(c, 0, sizeof *c);
    copy(c->id, sizeof c->id, id);
    copy(c->name, sizeof c->name, name);
    copy(c->callsign, sizeof c->callsign, callsign);
}

static void add_as_contact(struct codeplug *cp, const char *id, const char *name, const char *node)
{
    if (cp->nas_contacts >= CP_CONTACTS) return;
    struct cp_as_contact *c = &cp->as_contacts[cp->nas_contacts++];
    memset(c, 0, sizeof *c);
    copy(c->id, sizeof c->id, id);
    copy(c->name, sizeof c->name, name);
    copy(c->node, sizeof c->node, node);
}

void cp_free(struct codeplug *cp)
{
    for (int i = 0; i < cp->nservers; i++) free(cp->servers[i].extra);
    for (int i = 0; i < cp->ncontacts; i++) free(cp->contacts[i].extra);
    for (int i = 0; i < cp->nm17_contacts; i++) free(cp->m17_contacts[i].extra);
    for (int i = 0; i < cp->nel_contacts; i++) free(cp->el_contacts[i].extra);
    for (int i = 0; i < cp->nas_contacts; i++) free(cp->as_contacts[i].extra);
    for (int i = 0; i < cp->nmemories; i++) free(cp->memories[i].extra);
    for (int i = 0; i < cp->ndevices; i++) { free(cp->devices[i].extra); free(cp->devices[i].conn_extra); }
    free(cp->extra); free(cp->station_extra); free(cp->settings_extra); free(cp->codecs_extra);
    free(cp->dmr_extra); free(cp->dmr_contacts); free(cp->dmr_channels); free(cp->dmr_section); free(cp->modes);
    free(cp->m17_extra); free(cp->m17_contacts_raw); free(cp->m17_channels); free(cp->m17_section);
    free(cp->ysf_extra); free(cp->ysf_channels); free(cp->ysf_section);
    free(cp->ds_extra); free(cp->ds_channels); free(cp->ds_section);
    free(cp->sdr_extra); free(cp->sdr_channels); free(cp->sdr_section);
    free(cp->el_extra); free(cp->el_contacts_raw); free(cp->el_channels); free(cp->el_section);
    free(cp->as_extra); free(cp->as_contacts_raw); free(cp->as_channels); free(cp->as_section);
    memset(cp, 0, sizeof *cp);
}

void cp_default(struct codeplug *cp)
{
    memset(cp, 0, sizeof *cp);
    copy(cp->callsign, sizeof cp->callsign, "N0CALL");
    cp->dmr_id = 1234567;
    cp->tx_timeout = 180;
    copy(cp->tx_audio, sizeof cp->tx_audio, "mic");
    cp->volume = -1;
    cp->zone = -1;
    cp->memory = 1;
    cp->el_accept = 1;

    struct cp_server *s = &cp->servers[cp->nservers++];
    copy(s->id, sizeof s->id, "test");
    copy(s->name, sizeof s->name, "Test master");
    copy(s->module, sizeof s->module, "mmdvm-net");
    copy(s->host, sizeof s->host, "127.0.0.1");
    s->port = 62031;
    copy(s->password, sizeof s->password, "passw0rd");

    struct cp_device *d = &cp->devices[cp->ndevices++];
    copy(d->id, sizeof d->id, "dmr-net");
    copy(d->name, sizeof d->name, "DMR network");
    copy(d->module, sizeof d->module, "mmdvm-net");
    copy(d->server, sizeof d->server, "test");
    d = &cp->devices[cp->ndevices++];
    copy(d->id, sizeof d->id, "codec");
    copy(d->name, sizeof d->name, "Vocoder");
    copy(d->module, sizeof d->module, "ambe");
    copy(d->conn, sizeof d->conn, "usb");
    d->vid = 0x0403;
    d->pid = 0x6015;

    add_contact(cp, "tg-parrot", "Parrot", CP_GROUP, 9990);
    add_contact(cp, "tg-local", "Local", CP_GROUP, 9);
    add_contact(cp, "tg-ww", "Worldwide", CP_GROUP, 91);
    add_contact(cp, "tg-uk", "UK Wide", CP_GROUP, 2350);
    add_memory(cp, 1, "Parrot", "tg-parrot", 9990, 2);
    add_memory(cp, 2, "Local", "tg-local", 9, 2);
    add_memory(cp, 3, "UK Wide", "tg-uk", 2350, 2);
    add_memory(cp, 4, "Worldwide", "tg-ww", 91, 1);

    /* M17: the test reflector (tools/m17refl), on this phone too */
    s = &cp->servers[cp->nservers++];
    copy(s->id, sizeof s->id, "test-m17");
    copy(s->name, sizeof s->name, "Test reflector");
    copy(s->module, sizeof s->module, "m17-net");
    copy(s->host, sizeof s->host, "127.0.0.1");
    s->port = 17000;
    d = &cp->devices[cp->ndevices++];
    copy(d->id, sizeof d->id, "m17-net");
    copy(d->name, sizeof d->name, "M17 network");
    copy(d->module, sizeof d->module, "m17-net");
    copy(d->server, sizeof d->server, "test-m17");
    cp->has_m17 = 1;
    add_m17_contact(cp, "m17-all", "All", "ALL");
    add_m17_memory(cp, 5, "M17 module A", "test-m17", 'A', "m17-all", "ALL");
    add_m17_memory(cp, 6, "M17 parrot", "test-m17", 'Z', "m17-all", "ALL");
}

/* ---------- reading ---------- */

static const struct cp_contact *contact_by_id(const struct codeplug *cp, const char *id)
{
    for (int i = 0; id[0] && i < cp->ncontacts; i++) if (!strcmp(cp->contacts[i].id, id)) return &cp->contacts[i];
    return NULL;
}

static const struct cp_m17_contact *m17_contact_by_id(const struct codeplug *cp, const char *id)
{
    for (int i = 0; id[0] && i < cp->nm17_contacts; i++) if (!strcmp(cp->m17_contacts[i].id, id)) return &cp->m17_contacts[i];
    return NULL;
}

static const struct cp_el_contact *el_contact_by_id(const struct codeplug *cp, const char *id)
{
    for (int i = 0; id[0] && i < cp->nel_contacts; i++) if (!strcmp(cp->el_contacts[i].id, id)) return &cp->el_contacts[i];
    return NULL;
}

static const struct cp_as_contact *as_contact_by_id(const struct codeplug *cp, const char *id)
{
    for (int i = 0; id[0] && i < cp->nas_contacts; i++) if (!strcmp(cp->as_contacts[i].id, id)) return &cp->as_contacts[i];
    return NULL;
}

static const struct cp_memory *memory_by_id(const struct codeplug *cp, const char *id)
{
    for (int i = 0; id[0] && i < cp->nmemories; i++) if (!strcmp(cp->memories[i].id, id)) return &cp->memories[i];
    return NULL;
}

/* a channel this app does not use: its number and id stay taken */
static void take(struct codeplug *cp, const char *ch, const char *e)
{
    if (cp->ntaken >= CP_TAKEN) return;
    struct cp_taken *t = &cp->taken[cp->ntaken++];
    t->number = (int)jr_int_or(ch, e, "number", 0);
    t->id[0] = 0;
    jr_str(ch, e, "id", t->id, sizeof t->id);
}

static void take_all(struct codeplug *cp, const char *section, const char *e)
{
    for (const char *v = t48_json_first(t48_json_get(section, e, "channels"), e); v; v = t48_json_next(v, e)) take(cp, v, e);
}

/* text to the end of a list kept as it came: "a" then "a,b" */
static void append_raw(char **list, const char *item)
{
    size_t had = *list ? strlen(*list) : 0, add = strlen(item);
    char *n = realloc(*list, had + add + 2);
    if (!n) return;
    if (had) n[had++] = ',';
    memcpy(n + had, item, add + 1);
    *list = n;
}

struct modes_ctx { struct codeplug *cp; const char *e; };

/* the sections of modes this app does not have: their channels' numbers and ids are taken */
static int other_mode(const char *key, size_t kn, const char *v, const char *ve, void *arg)
{
    struct modes_ctx *m = arg;
    (void)ve;
    if (kn == 3 && (!memcmp(key, "dmr", 3) || !memcmp(key, "m17", 3) || !memcmp(key, "ysf", 3))) return 0;
    if (kn == 8 && !memcmp(key, "echolink", 8)) return 0;
    if (kn == 7 && !memcmp(key, "allstar", 7)) return 0;
    if (kn == 5 && !memcmp(key, "dstar", 5)) return 0;
    if (kn == 3 && !memcmp(key, "sdr", 3)) return 0;
    take_all(m->cp, v, m->e);
    return 0;
}

static int number_used(const struct codeplug *cp, int number)
{
    if (cp_memory_number((struct codeplug *)cp, number)) return 1;
    for (int i = 0; i < cp->ntaken; i++) if (cp->taken[i].number == number) return 1;
    return 0;
}

static void read_device(struct cp_device *x, const char *v, const char *e)
{
    jr_str(v, e, "id", x->id, sizeof x->id);
    jr_str(v, e, "name", x->name, sizeof x->name);
    jr_str(v, e, "module", x->module, sizeof x->module);
    jr_str(v, e, "server", x->server, sizeof x->server);
    const char *c = t48_json_get(v, e, "connection");
    jr_str(c, e, "type", x->conn, sizeof x->conn);
    x->vid = (unsigned)jr_int_or(c, e, "vid", 0);
    x->pid = (unsigned)jr_int_or(c, e, "pid", 0);
    jr_str(c, e, "product", x->product, sizeof x->product);
    jr_str(c, e, "host", x->host, sizeof x->host);
    x->port = (int)jr_int_or(c, e, "port", 0);
    if (x->port < 0 || x->port > 65535) x->port = 0;
}

static void read_dmr(struct codeplug *n, const char *dmr, const char *e);
static int read_m17(struct codeplug *n, const char *m17, const char *e, char *err, int errn);
static void read_ysf(struct codeplug *n, const char *ysf, const char *e);
static void read_ds(struct codeplug *n, const char *ds, const char *e);
static void read_sdr(struct codeplug *n, const char *sdr, const char *e);
static int read_el(struct codeplug *n, const char *el, const char *e, char *err, int errn);
static int read_as(struct codeplug *n, const char *as, const char *e, char *err, int errn);

/* format version 2: what RADIO-DESIGN's code plug and codeplug.md describe */
/* The zones, as the app uses them: each with an id, its channels by number, those it
 * has (one not in the file, or not usable here, is left out; one twice, once). The
 * array itself stays in the file's other members, written back as it came. */
static void read_zones(struct codeplug *n, const char *zs, const char *e)
{
    n->nzones = 0;
    for (const char *v = t48_json_first(zs, e); v && n->nzones < CP_ZONES; v = t48_json_next(v, e)) {
        struct cp_zone *z = &n->zones[n->nzones];
        memset(z, 0, sizeof *z);
        if (!jr_str(v, e, "id", z->id, sizeof z->id) || !z->id[0]) continue;
        int dup = 0;
        for (int i = 0; i < n->nzones; i++) if (!strcmp(n->zones[i].id, z->id)) dup = 1;
        if (dup) continue;
        if (!jr_str(v, e, "name", z->name, sizeof z->name) || !z->name[0]) memcpy(z->name, z->id, sizeof z->id);   /* named by its id */
        for (const char *c = t48_json_first(t48_json_get(v, e, "channels"), e); c && z->n < CP_MEMORIES; c = t48_json_next(c, e)) {
            char id[CP_ID];
            if (!t48_json_str(c, e, id, sizeof id)) continue;
            const struct cp_memory *m = memory_by_id(n, id);
            if (!m || cp_in_zone(n, n->nzones, m->number)) continue;
            z->numbers[z->n++] = m->number;
        }
        n->nzones++;
    }
}

int cp_in_zone(const struct codeplug *cp, int zone, int number)
{
    if (zone < 0 || zone >= CP_ZONES) return 1;
    const struct cp_zone *z = &cp->zones[zone];
    for (int i = 0; i < z->n; i++) if (z->numbers[i] == number) return 1;
    return 0;
}

static int read_v2(struct codeplug *n, const char *b, const char *e, char *err, int errn)
{
    const char *st = t48_json_get(b, e, "station"), *set = t48_json_get(b, e, "settings");
    char channel[CP_ID] = "", zone[CP_ID] = "";
    jr_str(st, e, "callsign", n->callsign, sizeof n->callsign);
    jr_str(set, e, "zone", zone, sizeof zone);
    n->tx_timeout = (int)jr_int_or(set, e, "tx_timeout", 180);
    jr_str(set, e, "tx_audio", n->tx_audio, sizeof n->tx_audio);
    jr_str(set, e, "channel", channel, sizeof channel);
    n->volume = (int)jr_int_or(set, e, "volume", -1);
    const char *codecs = set ? t48_json_get(set, e, "codecs") : NULL;
    if (codecs) {
        for (int i = 0; i < CP_CODECS; i++) {
            char *u = n->codec_use[i];
            jr_str(codecs, e, cp_codec_names[i], u, sizeof n->codec_use[i]);
            if (!strcmp(u, "auto")) u[0] = 0;
            if (!strcmp(u, "device") && i == 2) {   /* no AMBE device does Codec2 */
                snprintf(err, (size_t)errn, "settings.codecs: codec2-3200 cannot be the device's");
                return -1;
            }
        }
        n->codecs_extra = jr_extra(codecs, e, cp_codec_names);
    }
    n->extra = jr_extra(b, e, K_TOP);
    n->station_extra = st ? jr_extra(st, e, K_STATION) : NULL;
    n->settings_extra = set ? jr_extra(set, e, K_SETTINGS) : NULL;

    for (const char *v = t48_json_first(t48_json_get(b, e, "devices"), e); v && n->ndevices < CP_DEVICES; v = t48_json_next(v, e)) {
        struct cp_device *x = &n->devices[n->ndevices++];
        read_device(x, v, e);
        x->extra = jr_extra(v, e, K_DEVICE);
        const char *c = t48_json_get(v, e, "connection");
        x->conn_extra = c ? jr_extra(c, e, K_CONN) : NULL;
    }
    for (const char *v = t48_json_first(t48_json_get(b, e, "servers"), e); v && n->nservers < CP_SERVERS; v = t48_json_next(v, e)) {
        struct cp_server *x = &n->servers[n->nservers++];
        jr_str(v, e, "id", x->id, sizeof x->id);
        jr_str(v, e, "name", x->name, sizeof x->name);
        jr_str(v, e, "module", x->module, sizeof x->module);
        jr_str(v, e, "host", x->host, sizeof x->host);
        x->port = (int)jr_int_or(v, e, "port", 62031);
        jr_str(v, e, "password", x->password, sizeof x->password);
        jr_str(v, e, "options", x->options, sizeof x->options);
        jr_str(v, e, "designator", x->designator, sizeof x->designator);
        jr_str(v, e, "url", x->url, sizeof x->url);
        if (!strcmp(x->module, "m17-net") && !t48_json_get(v, e, "port")) x->port = 17000;
        if (!strcmp(x->module, "ysf-net") && !t48_json_get(v, e, "port")) x->port = YSF_PORT;
        char proto[16] = "";
        jr_str(v, e, "protocol", proto, sizeof proto);
        x->ds_dcs = !strcmp(proto, "dcs") || (!proto[0] && !strncasecmp(x->designator, "DCS", 3));
        if (!strcmp(x->module, "dstar-net") && !t48_json_get(v, e, "port")) x->port = x->ds_dcs ? 30051 : 30001;
        if (!strcmp(x->module, "echolink-net") && !t48_json_get(v, e, "port")) x->port = EL_DIR_PORT;
        x->rtp_port = (int)jr_int_or(v, e, "rtp_port", 0);
        x->peer_port = (int)jr_int_or(v, e, "peer_rtp_port", 0);
        if (x->rtp_port < 0 || x->rtp_port > 65534) x->rtp_port = 0;
        if (x->peer_port < 0 || x->peer_port > 65534) x->peer_port = 0;
        char login[16] = "";
        jr_str(v, e, "login", login, sizeof login);
        x->plain_login = !strcmp(login, "plain");
        x->proxy_host_set = jr_str(v, e, "proxy_host", x->proxy_host, sizeof x->proxy_host);
        x->proxy_port = (int)jr_int_or(v, e, "proxy_port", 0);
        if (x->proxy_port < 0 || x->proxy_port > 65535) x->proxy_port = 0;
        jr_str(v, e, "proxy_password", x->proxy_password, sizeof x->proxy_password);
        char auth[16] = "";
        jr_str(v, e, "auth", auth, sizeof auth);
        x->as_iax_auth = !strcmp(auth, "iax");
        jr_str(v, e, "iax_user", x->iax_user, sizeof x->iax_user);
        jr_str(v, e, "token_url", x->token_url, sizeof x->token_url);
        if (!strcmp(x->module, "allstar-net") && !t48_json_get(v, e, "port")) x->port = 443;
        x->extra = jr_extra(v, e, K_SERVER);
    }

    const char *modes = t48_json_get(b, e, "modes"), *dmr = t48_json_get(modes, e, "dmr");
    struct modes_ctx mc = {n, e};
    if (modes && jr_each(modes, e, other_mode, &mc) < 0) { snprintf(err, (size_t)errn, "modes is not an object"); return -1; }
    n->modes = modes ? jr_extra(modes, e, K_MODES) : NULL;
    if (dmr && jr_int_or(dmr, e, "version", 1) > DMR_VERSION) {
        /* a newer app's DMR: kept whole, its channels' numbers taken, none of it used */
        n->dmr_section = jr_raw(dmr, e);
        take_all(n, dmr, e);
        snprintf(n->note, sizeof n->note, "DMR is from a newer RadioHead: not shown");
        dmr = NULL;
    }
    if (dmr) read_dmr(n, dmr, e);
    const char *ysf = t48_json_get(modes, e, "ysf");
    if (ysf && jr_int_or(ysf, e, "version", 1) > YSF_VERSION) {
        n->ysf_section = jr_raw(ysf, e);
        take_all(n, ysf, e);
        if (!n->note[0]) snprintf(n->note, sizeof n->note, "YSF is from a newer RadioHead: not shown");
        n->has_ysf = 1;
        ysf = NULL;
    }
    if (ysf) read_ysf(n, ysf, e);
    const char *ds = t48_json_get(modes, e, "dstar");
    if (ds && jr_int_or(ds, e, "version", 1) > DS_VERSION) {
        n->ds_section = jr_raw(ds, e);
        take_all(n, ds, e);
        if (!n->note[0]) snprintf(n->note, sizeof n->note, "D-STAR is from a newer RadioHead: not shown");
        n->has_ds = 1;
        ds = NULL;
    }
    if (ds) read_ds(n, ds, e);
    const char *sdr = t48_json_get(modes, e, "sdr");
    if (sdr && jr_int_or(sdr, e, "version", 1) > SDR_VERSION) {
        n->sdr_section = jr_raw(sdr, e);
        take_all(n, sdr, e);
        if (!n->note[0]) snprintf(n->note, sizeof n->note, "SDR is from a newer RadioHead: not shown");
        n->has_sdr = 1;
        sdr = NULL;
    }
    if (sdr) read_sdr(n, sdr, e);
    const char *m17 = t48_json_get(modes, e, "m17");
    if (m17 && jr_int_or(m17, e, "version", 1) > M17_VERSION) {
        n->m17_section = jr_raw(m17, e);
        take_all(n, m17, e);
        if (!n->note[0]) snprintf(n->note, sizeof n->note, "M17 is from a newer RadioHead: not shown");
        n->has_m17 = 1;
        m17 = NULL;
    }
    if (m17 && read_m17(n, m17, e, err, errn) < 0) return -1;
    const char *el = t48_json_get(modes, e, "echolink");
    if (el && jr_int_or(el, e, "version", 1) > EL_VERSION) {
        n->el_section = jr_raw(el, e);
        take_all(n, el, e);
        if (!n->note[0]) snprintf(n->note, sizeof n->note, "EchoLink is from a newer RadioHead: not shown");
        n->has_el = 1;
        el = NULL;
    }
    if (el && read_el(n, el, e, err, errn) < 0) return -1;
    const char *as = t48_json_get(modes, e, "allstar");
    if (as && jr_int_or(as, e, "version", 1) > AS_VERSION) {
        n->as_section = jr_raw(as, e);
        take_all(n, as, e);
        if (!n->note[0]) snprintf(n->note, sizeof n->note, "AllStarLink is from a newer RadioHead: not shown");
        n->has_as = 1;
        as = NULL;
    }
    if (as && read_as(n, as, e, err, errn) < 0) return -1;
    const struct cp_memory *last = memory_by_id(n, channel);
    n->memory = last ? last->number : n->nmemories ? n->memories[0].number : 0;
    read_zones(n, t48_json_get(b, e, "zones"), e);
    n->zone = -1;
    for (int i = 0; i < n->nzones && zone[0]; i++) if (!strcmp(n->zones[i].id, zone)) n->zone = i;
    return 0;
}

/* a channel this app cannot use: kept as it came, its number and id taken */
static void keep_channel(struct codeplug *n, char **list, const char *v, const char *e)
{
    int number = (int)jr_int_or(v, e, "number", 0);
    if (number > 0 && number_used(n, number) && !n->note[0]) snprintf(n->note, sizeof n->note, "Channel %d is in the code plug twice", number);
    char *raw = jr_raw(v, e);
    if (raw) { append_raw(list, raw); free(raw); }
    take(n, v, e);
}

static void read_dmr(struct codeplug *n, const char *dmr, const char *e)
{
    n->dmr_id = (uint32_t)jr_int_or(dmr, e, "radio_id", 0);
    n->dmr_id_lookup_set = jr_str(dmr, e, "id_lookup", n->dmr_id_lookup, sizeof n->dmr_id_lookup);
    n->dmr_extra = jr_extra(dmr, e, K_DMR);
    for (const char *v = t48_json_first(t48_json_get(dmr, e, "contacts"), e); v; v = t48_json_next(v, e)) {
        char call[16] = "group", id[CP_ID] = "";
        jr_str(v, e, "id", id, sizeof id);
        if (n->ncontacts >= CP_CONTACTS || !id[0] || contact_by_id(n, id)) {
            /* no room, no id or the same id twice: kept, not used */
            char *raw = jr_raw(v, e);
            if (raw) { append_raw(&n->dmr_contacts, raw); free(raw); }
            continue;
        }
        struct cp_contact *x = &n->contacts[n->ncontacts++];
        copy(x->id, sizeof x->id, id);
        jr_str(v, e, "name", x->name, sizeof x->name);
        jr_str(v, e, "call", call, sizeof call);
        x->kind = !strcmp(call, "private") ? CP_PRIVATE : CP_GROUP;
        x->dmr_id = (uint32_t)jr_int_or(v, e, "number", 0);
        x->extra = jr_extra(v, e, K_CONTACT);
    }
    /* the channels this app can use: through a server, with a contact it has, a number of their own */
    for (const char *v = t48_json_first(t48_json_get(dmr, e, "channels"), e); v; v = t48_json_next(v, e)) {
        char contact[CP_ID] = "", id[CP_ID] = "";
        int number = (int)jr_int_or(v, e, "number", 0);
        jr_str(v, e, "contact", contact, sizeof contact);
        jr_str(v, e, "id", id, sizeof id);
        const struct cp_contact *c = contact_by_id(n, contact);
        int usable = n->nmemories < CP_MEMORIES && number > 0 && id[0] && c && !t48_json_get(v, e, "rf") &&
                     !number_used(n, number) && !memory_by_id(n, id);
        if (!usable) { keep_channel(n, &n->dmr_channels, v, e); continue; }
        struct cp_memory *x = &n->memories[n->nmemories++];
        copy(x->id, sizeof x->id, id);
        x->number = number;
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->mode, sizeof x->mode, "dmr");
        jr_str(v, e, "server", x->server, sizeof x->server);
        copy(x->contact, sizeof x->contact, c->id);
        x->kind = c->kind;
        x->dmr_id = c->dmr_id;
        x->slot = (int)jr_int_or(v, e, "slot", 1) == 2 ? 2 : 1;
        x->extra = jr_extra(v, e, K_CHANNEL);
    }
}

/* the YSF section: channels through a server, a YSF reflector, with the
 * DG-ID to send. YSF has no talkgroups or destinations on a reflector: every
 * call goes to ALL. */
static void read_ysf(struct codeplug *n, const char *ysf, const char *e)
{
    n->has_ysf = 1;
    n->ysf_extra = jr_extra(ysf, e, K_YSF);
    for (const char *v = t48_json_first(t48_json_get(ysf, e, "channels"), e); v; v = t48_json_next(v, e)) {
        char id[CP_ID] = "";
        int number = (int)jr_int_or(v, e, "number", 0);
        jr_str(v, e, "id", id, sizeof id);
        int usable = n->nmemories < CP_MEMORIES && number > 0 && id[0] && !t48_json_get(v, e, "rf") &&
                     !number_used(n, number) && !memory_by_id(n, id);
        if (!usable) { keep_channel(n, &n->ysf_channels, v, e); continue; }
        struct cp_memory *x = &n->memories[n->nmemories++];
        copy(x->id, sizeof x->id, id);
        x->number = number;
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->mode, sizeof x->mode, "ysf");
        jr_str(v, e, "server", x->server, sizeof x->server);
        copy(x->callsign, sizeof x->callsign, "ALL");
        x->dg_id = (int)jr_int_or(v, e, "dg_id", 0);
        if (x->dg_id < 0 || x->dg_id > 99) x->dg_id = 0;
        x->extra = jr_extra(v, e, K_YSF_CHANNEL);
    }
}

/* the D-STAR section: the message the slow data carries, MY's suffix, and
 * channels through a server (a reflector) to one of its modules, with UR
 * (CQCQCQ if missing). */
static void read_ds(struct codeplug *n, const char *ds, const char *e)
{
    n->has_ds = 1;
    n->ds_extra = jr_extra(ds, e, K_DS);
    jr_str(ds, e, "message", n->ds_message, DS_MESSAGE + 1);
    jr_str(ds, e, "suffix", n->ds_suffix, 5);
    for (const char *v = t48_json_first(t48_json_get(ds, e, "channels"), e); v; v = t48_json_next(v, e)) {
        char id[CP_ID] = "", mod[4] = "", ur[16] = "";
        int number = (int)jr_int_or(v, e, "number", 0);
        jr_str(v, e, "id", id, sizeof id);
        jr_str(v, e, "reflector_module", mod, sizeof mod);
        int usable = n->nmemories < CP_MEMORIES && number > 0 && id[0] && mod[0] >= 'A' && mod[0] <= 'Z' && !mod[1] &&
                     !t48_json_get(v, e, "rf") && !number_used(n, number) && !memory_by_id(n, id);
        if (!usable) { keep_channel(n, &n->ds_channels, v, e); continue; }
        struct cp_memory *x = &n->memories[n->nmemories++];
        copy(x->id, sizeof x->id, id);
        x->number = number;
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->mode, sizeof x->mode, "dstar");
        jr_str(v, e, "server", x->server, sizeof x->server);
        x->module = mod[0];
        jr_str(v, e, "ur", ur, 9);
        for (char *q = ur; *q; q++) if (*q >= 'a' && *q <= 'z') *q = (char)(*q - 32);
        copy(x->callsign, sizeof x->callsign, ur[0] ? ur : "CQCQCQ");
        x->extra = jr_extra(v, e, K_DS_CHANNEL);
    }
}

/* the SDR section: channels on a receiver (a server whose module is an SDR
 * service), each a frequency, a demodulator, a filter width and the
 * waterfall's view. Frequencies run from 0 to 30 MHz. */
static void read_sdr(struct codeplug *n, const char *sdr, const char *e)
{
    n->has_sdr = 1;
    n->sdr_extra = jr_extra(sdr, e, K_SDR);
    n->sdr_directory_set = jr_str(sdr, e, "directory", n->sdr_directory, sizeof n->sdr_directory);
    for (const char *v = t48_json_first(t48_json_get(sdr, e, "channels"), e); v; v = t48_json_next(v, e)) {
        char id[CP_ID] = "", demod[8] = "";
        int number = (int)jr_int_or(v, e, "number", 0);
        long long f = jr_int_or(v, e, "frequency", -1);
        jr_str(v, e, "id", id, sizeof id);
        jr_str(v, e, "demod", demod, sizeof demod);
        for (char *q = demod; *q; q++) if (*q >= 'A' && *q <= 'Z') *q = (char)(*q + 32);
        int demod_ok = !strcmp(demod, "usb") || !strcmp(demod, "lsb") || !strcmp(demod, "cwu") || !strcmp(demod, "cwl") || !strcmp(demod, "am");
        int usable = n->nmemories < CP_MEMORIES && number > 0 && id[0] && f >= 0 && f <= 30000000 && demod_ok &&
                     !t48_json_get(v, e, "rf") && !number_used(n, number) && !memory_by_id(n, id);
        if (!usable) { keep_channel(n, &n->sdr_channels, v, e); continue; }
        struct cp_memory *x = &n->memories[n->nmemories++];
        copy(x->id, sizeof x->id, id);
        x->number = number;
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->mode, sizeof x->mode, "sdr");
        jr_str(v, e, "server", x->server, sizeof x->server);
        x->freq = f;
        copy(x->demod, sizeof x->demod, demod);
        x->bandwidth = (int)jr_int_or(v, e, "bandwidth", 0);
        if (x->bandwidth < 0 || x->bandwidth > 20000) x->bandwidth = 0;
        x->span = jr_int_or(v, e, "span", 0);
        if (x->span < 0 || x->span > 30000000) x->span = 0;
        x->extra = jr_extra(v, e, K_SDR_CHANNEL);
    }
}

/* the M17 section: contacts by callsign; channels through a server, to a
 * reflector module, with a contact as the destination. A contact whose
 * callsign M17 cannot carry refuses the code plug: a call to it would go
 * somewhere else. */
static int read_m17(struct codeplug *n, const char *m17, const char *e, char *err, int errn)
{
    n->has_m17 = 1;
    n->m17_extra = jr_extra(m17, e, K_M17);
    for (const char *v = t48_json_first(t48_json_get(m17, e, "contacts"), e); v; v = t48_json_next(v, e)) {
        char id[CP_ID] = "", call[40] = "";
        uint8_t a[6];
        jr_str(v, e, "id", id, sizeof id);
        jr_str(v, e, "callsign", call, sizeof call);
        if (call[0] && m17_addr_encode(call, a) < 0) {
            snprintf(err, (size_t)errn, "bad M17 callsign %.10s", call);
            return -1;
        }
        if (n->nm17_contacts >= CP_CONTACTS || !id[0] || !call[0] || m17_contact_by_id(n, id)) {
            char *raw = jr_raw(v, e);
            if (raw) { append_raw(&n->m17_contacts_raw, raw); free(raw); }
            continue;
        }
        struct cp_m17_contact *x = &n->m17_contacts[n->nm17_contacts++];
        copy(x->id, sizeof x->id, id);
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->callsign, sizeof x->callsign, call);
        x->extra = jr_extra(v, e, K_M17_CONTACT);
    }
    for (const char *v = t48_json_first(t48_json_get(m17, e, "channels"), e); v; v = t48_json_next(v, e)) {
        char contact[CP_ID] = "", id[CP_ID] = "", module[4] = "";
        int number = (int)jr_int_or(v, e, "number", 0);
        long long can = jr_int_or(v, e, "can", 0);
        jr_str(v, e, "contact", contact, sizeof contact);
        jr_str(v, e, "id", id, sizeof id);
        jr_str(v, e, "reflector_module", module, sizeof module);
        const struct cp_m17_contact *c = m17_contact_by_id(n, contact);
        int usable = n->nmemories < CP_MEMORIES && number > 0 && id[0] && c && !t48_json_get(v, e, "rf") &&
                     module[0] >= 'A' && module[0] <= 'Z' && !module[1] && can >= 0 && can <= 15 &&
                     !number_used(n, number) && !memory_by_id(n, id);
        if (!usable) { keep_channel(n, &n->m17_channels, v, e); continue; }
        struct cp_memory *x = &n->memories[n->nmemories++];
        copy(x->id, sizeof x->id, id);
        x->number = number;
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->mode, sizeof x->mode, "m17");
        jr_str(v, e, "server", x->server, sizeof x->server);
        copy(x->contact, sizeof x->contact, c->id);
        copy(x->callsign, sizeof x->callsign, c->callsign);
        x->module = module[0];
        x->can = (int)can;
        x->extra = jr_extra(v, e, K_M17_CHANNEL);
    }
    return 0;
}

/* the EchoLink section: the operator's name and location, contacts by callsign,
 * channels through a server to a contact. A contact whose callsign cannot be
 * one refuses the code plug, as for M17. */
static int read_el(struct codeplug *n, const char *el, const char *e, char *err, int errn)
{
    n->has_el = 1;
    n->el_extra = jr_extra(el, e, K_EL);
    jr_str(el, e, "name", n->el_name, sizeof n->el_name);
    jr_str(el, e, "location", n->el_location, sizeof n->el_location);
    n->el_accept = jr_bool_or(el, e, "accept_calls", 1);
    for (const char *v = t48_json_first(t48_json_get(el, e, "contacts"), e); v; v = t48_json_next(v, e)) {
        char id[CP_ID] = "", call[40] = "";
        jr_str(v, e, "id", id, sizeof id);
        jr_str(v, e, "callsign", call, sizeof call);
        if (call[0] && !el_callsign_ok(call)) {
            snprintf(err, (size_t)errn, "bad EchoLink callsign %.10s", call);
            return -1;
        }
        if (n->nel_contacts >= CP_CONTACTS || !id[0] || !call[0] || el_contact_by_id(n, id)) {
            char *raw = jr_raw(v, e);
            if (raw) { append_raw(&n->el_contacts_raw, raw); free(raw); }
            continue;
        }
        struct cp_el_contact *x = &n->el_contacts[n->nel_contacts++];
        copy(x->id, sizeof x->id, id);
        jr_str(v, e, "name", x->name, sizeof x->name);
        for (int i = 0; call[i]; i++) if (call[i] >= 'a' && call[i] <= 'z') call[i] = (char)(call[i] - 32);
        copy(x->callsign, sizeof x->callsign, call);
        x->node = (int)jr_int_or(v, e, "node", 0);
        x->extra = jr_extra(v, e, K_EL_CONTACT);
    }
    for (const char *v = t48_json_first(t48_json_get(el, e, "channels"), e); v; v = t48_json_next(v, e)) {
        char contact[CP_ID] = "", id[CP_ID] = "";
        int number = (int)jr_int_or(v, e, "number", 0);
        jr_str(v, e, "contact", contact, sizeof contact);
        jr_str(v, e, "id", id, sizeof id);
        const struct cp_el_contact *c = el_contact_by_id(n, contact);
        int usable = n->nmemories < CP_MEMORIES && number > 0 && id[0] && c && !t48_json_get(v, e, "rf") &&
                     !number_used(n, number) && !memory_by_id(n, id);
        if (!usable) { keep_channel(n, &n->el_channels, v, e); continue; }
        struct cp_memory *x = &n->memories[n->nmemories++];
        copy(x->id, sizeof x->id, id);
        x->number = number;
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->mode, sizeof x->mode, "echolink");
        jr_str(v, e, "server", x->server, sizeof x->server);
        copy(x->contact, sizeof x->contact, c->id);
        copy(x->callsign, sizeof x->callsign, c->callsign);
        x->extra = jr_extra(v, e, K_EL_CHANNEL);
    }
    return 0;
}

/* the AllStarLink section: nodes by number, channels through a server to a node.
 * A node number that cannot be one refuses the code plug, as for M17. */
static int read_as(struct codeplug *n, const char *as, const char *e, char *err, int errn)
{
    n->has_as = 1;
    n->as_extra = jr_extra(as, e, K_AS);
    jr_str(as, e, "client_id", n->as_client_id, sizeof n->as_client_id);
    if (!as_uuid_ok(n->as_client_id)) n->as_client_id[0] = 0;   /* made again */
    for (const char *v = t48_json_first(t48_json_get(as, e, "contacts"), e); v; v = t48_json_next(v, e)) {
        char id[CP_ID] = "", node[16] = "";
        jr_str(v, e, "id", id, sizeof id);
        jr_str(v, e, "node", node, sizeof node);
        if (node[0] && !as_node_ok(node)) { snprintf(err, (size_t)errn, "bad AllStarLink node %.10s", node); return -1; }
        if (n->nas_contacts >= CP_CONTACTS || !id[0] || !node[0] || as_contact_by_id(n, id)) {
            char *raw = jr_raw(v, e);
            if (raw) { append_raw(&n->as_contacts_raw, raw); free(raw); }
            continue;
        }
        struct cp_as_contact *x = &n->as_contacts[n->nas_contacts++];
        copy(x->id, sizeof x->id, id);
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->node, sizeof x->node, node);
        jr_str(v, e, "host", x->host, sizeof x->host);
        x->port = (int)jr_int_or(v, e, "port", 0);
        if (x->port < 0 || x->port > 65535) x->port = 0;
        x->extra = jr_extra(v, e, K_AS_CONTACT);
    }
    for (const char *v = t48_json_first(t48_json_get(as, e, "channels"), e); v; v = t48_json_next(v, e)) {
        char contact[CP_ID] = "", id[CP_ID] = "";
        int number = (int)jr_int_or(v, e, "number", 0);
        jr_str(v, e, "contact", contact, sizeof contact);
        jr_str(v, e, "id", id, sizeof id);
        const struct cp_as_contact *c = as_contact_by_id(n, contact);
        int usable = n->nmemories < CP_MEMORIES && number > 0 && id[0] && c && !t48_json_get(v, e, "rf") &&
                     !number_used(n, number) && !memory_by_id(n, id);
        if (!usable) { keep_channel(n, &n->as_channels, v, e); continue; }
        struct cp_memory *x = &n->memories[n->nmemories++];
        copy(x->id, sizeof x->id, id);
        x->number = number;
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->mode, sizeof x->mode, "allstar");
        jr_str(v, e, "server", x->server, sizeof x->server);
        copy(x->contact, sizeof x->contact, c->id);
        copy(x->callsign, sizeof x->callsign, c->node);
        x->extra = jr_extra(v, e, K_AS_CHANNEL);
    }
    return 0;
}

/* format version 1, which RadioHead 0.1.0 wrote: contacts and memories at the top level,
 * a memory's values in "values". Read once, and written back as version 2. */
static int read_v1(struct codeplug *n, const char *b, const char *e)
{
    const char *st = t48_json_get(b, e, "station"), *set = t48_json_get(b, e, "settings");
    jr_str(st, e, "callsign", n->callsign, sizeof n->callsign);
    n->dmr_id = (uint32_t)jr_int_or(st, e, "dmr_id", 0);
    n->tx_timeout = (int)jr_int_or(set, e, "tx_timeout", 180);
    jr_str(set, e, "tx_audio", n->tx_audio, sizeof n->tx_audio);
    n->memory = (int)jr_int_or(set, e, "memory", 1);
    for (const char *v = t48_json_first(t48_json_get(b, e, "servers"), e); v && n->nservers < CP_SERVERS; v = t48_json_next(v, e)) {
        struct cp_server *x = &n->servers[n->nservers++];
        jr_str(v, e, "id", x->id, sizeof x->id);
        jr_str(v, e, "name", x->name, sizeof x->name);
        jr_str(v, e, "module", x->module, sizeof x->module);
        jr_str(v, e, "host", x->host, sizeof x->host);
        x->port = (int)jr_int_or(v, e, "port", 62031);
        jr_str(v, e, "password", x->password, sizeof x->password);
        jr_str(t48_json_get(v, e, "values"), e, "options", x->options, sizeof x->options);
    }
    for (const char *v = t48_json_first(t48_json_get(b, e, "devices"), e); v && n->ndevices < CP_DEVICES; v = t48_json_next(v, e))
        read_device(&n->devices[n->ndevices++], v, e);
    for (const char *v = t48_json_first(t48_json_get(b, e, "contacts"), e); v && n->ncontacts < CP_CONTACTS; v = t48_json_next(v, e)) {
        struct cp_contact *x = &n->contacts[n->ncontacts++];
        jr_str(v, e, "id", x->id, sizeof x->id);
        jr_str(v, e, "name", x->name, sizeof x->name);
        const char *d = t48_json_get(v, e, "dmr");
        char k[16] = "group";
        jr_str(d, e, "kind", k, sizeof k);
        x->kind = !strcmp(k, "private") ? CP_PRIVATE : CP_GROUP;
        x->dmr_id = (uint32_t)jr_int_or(d, e, "dmr_id", 0);
    }
    for (const char *v = t48_json_first(t48_json_get(b, e, "memories"), e); v && n->nmemories < CP_MEMORIES; v = t48_json_next(v, e)) {
        struct cp_memory *x = &n->memories[n->nmemories];
        memset(x, 0, sizeof *x);
        jr_str(v, e, "id", x->id, sizeof x->id);
        x->number = (int)jr_int_or(v, e, "number", 0);
        jr_str(v, e, "name", x->name, sizeof x->name);
        copy(x->mode, sizeof x->mode, "dmr");
        const char *vals = t48_json_get(v, e, "values"), *c = t48_json_get(vals, e, "contact");
        jr_str(vals, e, "server", x->server, sizeof x->server);
        x->kind = CP_GROUP;
        char cid[CP_ID], k[16];
        if (t48_json_str(c, e, cid, sizeof cid)) {   /* a contact's id */
            const struct cp_contact *ct = contact_by_id(n, cid);
            if (ct) { copy(x->contact, sizeof x->contact, ct->id); x->kind = ct->kind; x->dmr_id = ct->dmr_id; }
        } else if (c) {                               /* the contact written out in the memory */
            if (jr_str(c, e, "kind", k, sizeof k)) x->kind = !strcmp(k, "private") ? CP_PRIVATE : CP_GROUP;
            x->dmr_id = (uint32_t)jr_int_or(c, e, "dmr_id", 0);
        }
        x->slot = (int)jr_int_or(vals, e, "slot", 1) == 2 ? 2 : 1;
        if (!x->id[0]) snprintf(x->id, sizeof x->id, "ch-%d", x->number);
        if (x->number > 0 && !cp_memory_number(n, x->number)) n->nmemories++;   /* a memory has a number of its own, or it is not one */
    }
    return 0;
}

int cp_load(struct codeplug *cp, const char *path, char *err, int errn)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, (size_t)errn, "no code plug"); return -1; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0) { fclose(f); snprintf(err, (size_t)errn, "code plug is empty"); return -1; }
    if (len > CP_FILE_MAX) { fclose(f); snprintf(err, (size_t)errn, "code plug is over %d KB", CP_FILE_MAX / 1024); return -1; }
    char *b = malloc((size_t)len + 1);
    if (!b || fread(b, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(b); snprintf(err, (size_t)errn, "cannot read"); return -1; }
    fclose(f);
    b[len] = 0;
    const char *e = b + len;
    char s[64];
    /* the whole file first: one cut short or broken is refused before anything is read from it */
    if (!jr_whole(b, e)) { free(b); snprintf(err, (size_t)errn, "code plug is not valid JSON"); return -1; }
    long long version = jr_int_or(b, e, "version", 0);
    if (!jr_str(b, e, "format", s, sizeof s) || strcmp(s, FORMAT)) {
        free(b); snprintf(err, (size_t)errn, "not a code plug"); return -1;
    }
    if (version > VERSION) { free(b); snprintf(err, (size_t)errn, "code plug is from a newer version"); return -1; }
    if (version < 1) { free(b); snprintf(err, (size_t)errn, "code plug has no version"); return -1; }
    struct codeplug *n = calloc(1, sizeof *n);
    if (!n) { free(b); snprintf(err, (size_t)errn, "out of memory"); return -1; }
    copy(n->tx_audio, sizeof n->tx_audio, "mic");
    n->volume = -1;
    n->zone = -1;
    n->el_accept = 1;
    int r = version == 1 ? read_v1(n, b, e) : read_v2(n, b, e, err, errn);
    free(b);
    if (r < 0) { cp_free(n); free(n); return -1; }
    if (n->tx_timeout < 1 || n->tx_timeout > 600) n->tx_timeout = 180;
    if (strcmp(n->tx_audio, "tone")) copy(n->tx_audio, sizeof n->tx_audio, "mic");
    if (n->volume < 0 || n->volume > 15) n->volume = -1;
    cp_free(cp);
    *cp = *n;
    free(n);
    return 0;
}

/* ---------- writing ---------- */

/* a lower-case form of a callsign for an id, without EchoLink's stars */
static void id_word(const char *call, char *low, int n)
{
    int o = 0;
    for (int j = 0; call[j] && o < n - 1; j++)
        if (call[j] != '*') low[o++] = call[j] >= 'A' && call[j] <= 'Z' ? (char)(call[j] + 32) : call[j];
    low[o] = 0;
}

/* The contact for a callsign or a DMR id in a mode's section, found or added (named
 * name, or the callsign or id if that is empty); NULL when there is no room. *added says which. */
static const struct cp_m17_contact *m17_contact_for(struct codeplug *cp, const char *call, const char *name, int *added)
{
    const struct cp_m17_contact *k = cp_m17_contact_find(cp, call);
    if (k || cp->nm17_contacts >= CP_CONTACTS) return k;
    char id[CP_ID], low[16];
    id_word(call, low, sizeof low);
    snprintf(id, sizeof id, "m17-%s", low);
    for (int k2 = 2; m17_contact_by_id(cp, id); k2++) snprintf(id, sizeof id, "m17-%s-%d", low, k2);
    add_m17_contact(cp, id, name && name[0] ? name : call, call);
    cp->has_m17 = 1;
    if (added) *added = 1;
    return &cp->m17_contacts[cp->nm17_contacts - 1];
}

static const struct cp_as_contact *as_contact_for(struct codeplug *cp, const char *node, const char *name, int *added)
{
    const struct cp_as_contact *k = cp_as_contact_find(cp, node);
    if (k || cp->nas_contacts >= CP_CONTACTS) return k;
    char id[CP_ID];
    snprintf(id, sizeof id, "as-%s", node);
    for (int k2 = 2; as_contact_by_id(cp, id); k2++) snprintf(id, sizeof id, "as-%s-%d", node, k2);
    add_as_contact(cp, id, name && name[0] ? name : node, node);
    cp->has_as = 1;
    if (added) *added = 1;
    return &cp->as_contacts[cp->nas_contacts - 1];
}

static const struct cp_el_contact *el_contact_for(struct codeplug *cp, const char *call, const char *name, int *added)
{
    const struct cp_el_contact *k = cp_el_contact_find(cp, call);
    if (k || cp->nel_contacts >= CP_CONTACTS) return k;
    char id[CP_ID], low[16];
    id_word(call, low, sizeof low);
    snprintf(id, sizeof id, "el-%s", low);
    for (int k2 = 2; el_contact_by_id(cp, id); k2++) snprintf(id, sizeof id, "el-%s-%d", low, k2);
    add_el_contact(cp, id, name && name[0] ? name : call, call);
    cp->has_el = 1;
    if (added) *added = 1;
    return &cp->el_contacts[cp->nel_contacts - 1];
}

static const struct cp_contact *dmr_contact_for(struct codeplug *cp, int kind, uint32_t dmr_id, const char *name, int *added)
{
    const struct cp_contact *c = cp_contact_find(cp, kind, dmr_id);
    if (c || cp->ncontacts >= CP_CONTACTS) return c;
    char id[CP_ID], dflt[CP_NAME];
    const char *pre = kind == CP_PRIVATE ? "pc" : "tg";
    snprintf(id, sizeof id, "%s-%u", pre, (unsigned)dmr_id);
    for (int k = 2; contact_by_id(cp, id); k++) snprintf(id, sizeof id, "%s-%u-%d", pre, (unsigned)dmr_id, k);
    if (kind == CP_PRIVATE) snprintf(dflt, sizeof dflt, "%u", (unsigned)dmr_id);
    else snprintf(dflt, sizeof dflt, "TG %u", (unsigned)dmr_id);
    add_contact(cp, id, name && name[0] ? name : dflt, kind, dmr_id);
    if (added) *added = 1;
    return &cp->contacts[cp->ncontacts - 1];
}

int cp_add_contact(struct codeplug *cp, const char *mode, int kind, uint32_t dmr_id, const char *callsign, const char *name)
{
    int added = 0;
    const void *k = NULL;
    /* a section kept whole, made by a newer app, is not this one's to add to */
    if ((!strcmp(mode, "dmr") && cp->dmr_section) || (!strcmp(mode, "m17") && cp->m17_section) ||
        (!strcmp(mode, "echolink") && cp->el_section) || (!strcmp(mode, "allstar") && cp->as_section)) return -2;
    if (!strcmp(mode, "dmr")) {
        if (!dmr_id || dmr_id > 16777215u || (kind != CP_GROUP && kind != CP_PRIVATE)) return -2;
        k = dmr_contact_for(cp, kind, dmr_id, name, &added);
    } else {
        if (!callsign || !callsign[0] || strlen(callsign) > 15) return -2;
        if (!strcmp(mode, "m17")) k = m17_contact_for(cp, callsign, name, &added);
        else if (!strcmp(mode, "echolink")) k = el_contact_for(cp, callsign, name, &added);
        else if (!strcmp(mode, "allstar")) {
            for (const char *p = callsign; *p; p++) if (*p < '0' || *p > '9') return -2;
            if (strlen(callsign) > 7) return -2;
            k = as_contact_for(cp, callsign, name, &added);
        }
        else return -2;
    }
    if (!k) return -1;
    return added ? 0 : 1;
}

/* Each channel refers to a contact by id. One whose contact is not in the file (a
 * talkgroup typed on the phone, then saved) is given one. */
static void give_contacts(struct codeplug *cp)
{
    for (int i = 0; i < cp->nmemories; i++) {
        struct cp_memory *m = &cp->memories[i];
        if (!strcmp(m->mode, "ysf") || !strcmp(m->mode, "dstar") || !strcmp(m->mode, "sdr")) continue;   /* no contacts */
        if (!strcmp(m->mode, "m17")) {
            const struct cp_m17_contact *k = m17_contact_by_id(cp, m->contact);
            if (k && !strcasecmp(k->callsign, m->callsign)) continue;
            k = m17_contact_for(cp, m->callsign, NULL, NULL);
            copy(m->contact, sizeof m->contact, k ? k->id : "");
            continue;
        }
        if (!strcmp(m->mode, "allstar")) {
            const struct cp_as_contact *k = as_contact_by_id(cp, m->contact);
            if (k && !strcmp(k->node, m->callsign)) continue;
            k = as_contact_for(cp, m->callsign, NULL, NULL);
            copy(m->contact, sizeof m->contact, k ? k->id : "");
            continue;
        }
        if (!strcmp(m->mode, "echolink")) {
            const struct cp_el_contact *k = el_contact_by_id(cp, m->contact);
            if (k && !strcasecmp(k->callsign, m->callsign)) continue;
            k = el_contact_for(cp, m->callsign, NULL, NULL);
            copy(m->contact, sizeof m->contact, k ? k->id : "");
            continue;
        }
        const struct cp_contact *c = contact_by_id(cp, m->contact);
        if (c && c->kind == m->kind && c->dmr_id == m->dmr_id) continue;
        c = dmr_contact_for(cp, m->kind, m->dmr_id, NULL, NULL);
        copy(m->contact, sizeof m->contact, c ? c->id : "");
    }
}

int cp_save(struct codeplug *cp, const char *path)
{
    size_t cap = CP_FILE_MAX + 1;   /* the file, and the zero jw puts after it */
    char *b = malloc(cap);
    if (!b) return -1;
    give_contacts(cp);
    struct jw w;
    jw_init(&w, b, cap);
    jw_obj(&w);
    jw_kstr(&w, "format", FORMAT);
    jw_kint(&w, "version", VERSION);
    jw_key(&w, "station"); jw_obj(&w);
    jw_kstr(&w, "callsign", cp->callsign);
    jw_members(&w, cp->station_extra);
    jw_obj_end(&w);
    jw_key(&w, "settings"); jw_obj(&w);
    jw_kint(&w, "tx_timeout", cp->tx_timeout);
    jw_kstr(&w, "tx_audio", cp->tx_audio);
    const struct cp_memory *last = cp_memory_number(cp, cp->memory);
    if (last) jw_kstr(&w, "channel", last->id);
    if (cp->zone >= 0 && cp->zone < cp->nzones) jw_kstr(&w, "zone", cp->zones[cp->zone].id);
    if (cp->volume >= 0) jw_kint(&w, "volume", cp->volume);
    int any = cp->codecs_extra != NULL;
    for (int i = 0; i < CP_CODECS; i++) if (cp->codec_use[i][0]) any = 1;
    if (any) {
        jw_key(&w, "codecs"); jw_obj(&w);
        for (int i = 0; i < CP_CODECS; i++) if (cp->codec_use[i][0]) jw_kstr(&w, cp_codec_names[i], cp->codec_use[i]);
        jw_members(&w, cp->codecs_extra);
        jw_obj_end(&w);
    }
    jw_members(&w, cp->settings_extra);
    jw_obj_end(&w);
    jw_key(&w, "devices"); jw_arr(&w);
    for (int i = 0; i < cp->ndevices; i++) {
        const struct cp_device *d = &cp->devices[i];
        jw_obj(&w);
        jw_kstr(&w, "id", d->id); jw_kstr(&w, "name", d->name); jw_kstr(&w, "module", d->module);
        if (d->server[0]) jw_kstr(&w, "server", d->server);
        if (d->conn[0] || d->conn_extra) {
            jw_key(&w, "connection"); jw_obj(&w);
            if (d->conn[0]) jw_kstr(&w, "type", d->conn);
            if (d->vid) jw_kint(&w, "vid", d->vid);
            if (d->pid) jw_kint(&w, "pid", d->pid);
            if (d->product[0]) jw_kstr(&w, "product", d->product);
            if (d->host[0]) jw_kstr(&w, "host", d->host);
            if (d->port) jw_kint(&w, "port", d->port);
            jw_members(&w, d->conn_extra);
            jw_obj_end(&w);
        }
        jw_members(&w, d->extra);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_key(&w, "servers"); jw_arr(&w);
    for (int i = 0; i < cp->nservers; i++) {
        const struct cp_server *s = &cp->servers[i];
        jw_obj(&w);
        jw_kstr(&w, "id", s->id); jw_kstr(&w, "name", s->name); jw_kstr(&w, "module", s->module);
        jw_kstr(&w, "host", s->host); jw_kint(&w, "port", s->port);
        if (s->password[0] || (strcmp(s->module, "m17-net") && strcmp(s->module, "ysf-net") && strcmp(s->module, "dstar-net") && !s->url[0]))
            jw_kstr(&w, "password", s->password);
        if (s->options[0]) jw_kstr(&w, "options", s->options);
        if (s->designator[0]) jw_kstr(&w, "designator", s->designator);
        if (s->url[0]) jw_kstr(&w, "url", s->url);
        if (!strcmp(s->module, "dstar-net")) jw_kstr(&w, "protocol", s->ds_dcs ? "dcs" : "dextra");
        if (s->rtp_port) jw_kint(&w, "rtp_port", s->rtp_port);
        if (s->peer_port) jw_kint(&w, "peer_rtp_port", s->peer_port);
        if (s->plain_login) jw_kstr(&w, "login", "plain");
        if (s->proxy_host_set || s->proxy_host[0]) jw_kstr(&w, "proxy_host", s->proxy_host);
        if (s->proxy_port) jw_kint(&w, "proxy_port", s->proxy_port);
        if (s->proxy_password[0]) jw_kstr(&w, "proxy_password", s->proxy_password);
        if (s->as_iax_auth) jw_kstr(&w, "auth", "iax");
        if (s->iax_user[0]) jw_kstr(&w, "iax_user", s->iax_user);
        if (s->token_url[0]) jw_kstr(&w, "token_url", s->token_url);
        jw_members(&w, s->extra);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_key(&w, "modes"); jw_obj(&w);
    jw_key(&w, "dmr");
    if (cp->dmr_section) jw_raw(&w, cp->dmr_section);
    else {
        jw_obj(&w);
        jw_kint(&w, "version", DMR_VERSION);
        jw_kint(&w, "radio_id", cp->dmr_id);
        if (cp->dmr_id_lookup_set) jw_kstr(&w, "id_lookup", cp->dmr_id_lookup);
        jw_key(&w, "contacts"); jw_arr(&w);
        for (int i = 0; i < cp->ncontacts; i++) {
            const struct cp_contact *c = &cp->contacts[i];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name);
            jw_kstr(&w, "call", c->kind == CP_PRIVATE ? "private" : "group");
            jw_kint(&w, "number", c->dmr_id);
            jw_members(&w, c->extra);
            jw_obj_end(&w);
        }
        if (cp->dmr_contacts) jw_raw(&w, cp->dmr_contacts);
        jw_arr_end(&w);
        jw_key(&w, "channels"); jw_arr(&w);
        for (int i = 0; i < cp->nmemories; i++) {
            const struct cp_memory *m = &cp->memories[i];
            if (strcmp(m->mode, "dmr")) continue;
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name);
            if (m->server[0]) jw_kstr(&w, "server", m->server);
            jw_kint(&w, "slot", m->slot);
            jw_kstr(&w, "contact", m->contact);
            jw_members(&w, m->extra);
            jw_obj_end(&w);
        }
        if (cp->dmr_channels) jw_raw(&w, cp->dmr_channels);
        jw_arr_end(&w);
        jw_members(&w, cp->dmr_extra);
        jw_obj_end(&w);
    }
    if (cp->ysf_section) {
        jw_key(&w, "ysf");
        jw_raw(&w, cp->ysf_section);
    } else if (cp->has_ysf) {
        jw_key(&w, "ysf"); jw_obj(&w);
        jw_kint(&w, "version", YSF_VERSION);
        jw_key(&w, "channels"); jw_arr(&w);
        for (int i = 0; i < cp->nmemories; i++) {
            const struct cp_memory *m = &cp->memories[i];
            if (strcmp(m->mode, "ysf")) continue;
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name);
            if (m->server[0]) jw_kstr(&w, "server", m->server);
            if (m->dg_id) jw_kint(&w, "dg_id", m->dg_id);
            jw_members(&w, m->extra);
            jw_obj_end(&w);
        }
        if (cp->ysf_channels) jw_raw(&w, cp->ysf_channels);
        jw_arr_end(&w);
        jw_members(&w, cp->ysf_extra);
        jw_obj_end(&w);
    }
    if (cp->ds_section) {
        jw_key(&w, "dstar");
        jw_raw(&w, cp->ds_section);
    } else if (cp->has_ds) {
        jw_key(&w, "dstar"); jw_obj(&w);
        jw_kint(&w, "version", DS_VERSION);
        if (cp->ds_message[0]) jw_kstr(&w, "message", cp->ds_message);
        if (cp->ds_suffix[0]) jw_kstr(&w, "suffix", cp->ds_suffix);
        jw_key(&w, "channels"); jw_arr(&w);
        for (int i = 0; i < cp->nmemories; i++) {
            const struct cp_memory *m = &cp->memories[i];
            char mod[2] = {m->module, 0};
            if (strcmp(m->mode, "dstar")) continue;
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name);
            if (m->server[0]) jw_kstr(&w, "server", m->server);
            jw_kstr(&w, "reflector_module", mod);
            if (strcmp(m->callsign, "CQCQCQ")) jw_kstr(&w, "ur", m->callsign);
            jw_members(&w, m->extra);
            jw_obj_end(&w);
        }
        if (cp->ds_channels) jw_raw(&w, cp->ds_channels);
        jw_arr_end(&w);
        jw_members(&w, cp->ds_extra);
        jw_obj_end(&w);
    }
    if (cp->sdr_section) {
        jw_key(&w, "sdr");
        jw_raw(&w, cp->sdr_section);
    } else if (cp->has_sdr) {
        jw_key(&w, "sdr"); jw_obj(&w);
        jw_kint(&w, "version", SDR_VERSION);
        if (cp->sdr_directory_set) jw_kstr(&w, "directory", cp->sdr_directory);
        jw_key(&w, "channels"); jw_arr(&w);
        for (int i = 0; i < cp->nmemories; i++) {
            const struct cp_memory *m = &cp->memories[i];
            if (strcmp(m->mode, "sdr")) continue;
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name);
            if (m->server[0]) jw_kstr(&w, "server", m->server);
            jw_kint(&w, "frequency", m->freq);
            jw_kstr(&w, "demod", m->demod);
            if (m->bandwidth) jw_kint(&w, "bandwidth", m->bandwidth);
            if (m->span) jw_kint(&w, "span", m->span);
            jw_members(&w, m->extra);
            jw_obj_end(&w);
        }
        if (cp->sdr_channels) jw_raw(&w, cp->sdr_channels);
        jw_arr_end(&w);
        jw_members(&w, cp->sdr_extra);
        jw_obj_end(&w);
    }
    if (cp->m17_section) {
        jw_key(&w, "m17");
        jw_raw(&w, cp->m17_section);
    } else if (cp->has_m17 || cp->nm17_contacts) {
        jw_key(&w, "m17"); jw_obj(&w);
        jw_kint(&w, "version", M17_VERSION);
        jw_key(&w, "contacts"); jw_arr(&w);
        for (int i = 0; i < cp->nm17_contacts; i++) {
            const struct cp_m17_contact *c = &cp->m17_contacts[i];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name); jw_kstr(&w, "callsign", c->callsign);
            jw_members(&w, c->extra);
            jw_obj_end(&w);
        }
        if (cp->m17_contacts_raw) jw_raw(&w, cp->m17_contacts_raw);
        jw_arr_end(&w);
        jw_key(&w, "channels"); jw_arr(&w);
        for (int i = 0; i < cp->nmemories; i++) {
            const struct cp_memory *m = &cp->memories[i];
            char mod[2] = {m->module, 0};
            if (strcmp(m->mode, "m17")) continue;
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name);
            if (m->server[0]) jw_kstr(&w, "server", m->server);
            jw_kstr(&w, "reflector_module", mod);
            jw_kint(&w, "can", m->can);
            jw_kstr(&w, "contact", m->contact);
            jw_members(&w, m->extra);
            jw_obj_end(&w);
        }
        if (cp->m17_channels) jw_raw(&w, cp->m17_channels);
        jw_arr_end(&w);
        jw_members(&w, cp->m17_extra);
        jw_obj_end(&w);
    }
    if (cp->el_section) {
        jw_key(&w, "echolink");
        jw_raw(&w, cp->el_section);
    } else if (cp->has_el || cp->nel_contacts) {
        jw_key(&w, "echolink"); jw_obj(&w);
        jw_kint(&w, "version", EL_VERSION);
        if (cp->el_name[0]) jw_kstr(&w, "name", cp->el_name);
        if (cp->el_location[0]) jw_kstr(&w, "location", cp->el_location);
        if (!cp->el_accept) jw_kbool(&w, "accept_calls", 0);
        jw_key(&w, "contacts"); jw_arr(&w);
        for (int i = 0; i < cp->nel_contacts; i++) {
            const struct cp_el_contact *c = &cp->el_contacts[i];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name); jw_kstr(&w, "callsign", c->callsign);
            if (c->node > 0) jw_kint(&w, "node", c->node);
            jw_members(&w, c->extra);
            jw_obj_end(&w);
        }
        if (cp->el_contacts_raw) jw_raw(&w, cp->el_contacts_raw);
        jw_arr_end(&w);
        jw_key(&w, "channels"); jw_arr(&w);
        for (int i = 0; i < cp->nmemories; i++) {
            const struct cp_memory *m = &cp->memories[i];
            if (strcmp(m->mode, "echolink")) continue;
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name);
            if (m->server[0]) jw_kstr(&w, "server", m->server);
            jw_kstr(&w, "contact", m->contact);
            jw_members(&w, m->extra);
            jw_obj_end(&w);
        }
        if (cp->el_channels) jw_raw(&w, cp->el_channels);
        jw_arr_end(&w);
        jw_members(&w, cp->el_extra);
        jw_obj_end(&w);
    }
    if (cp->as_section) {
        jw_key(&w, "allstar");
        jw_raw(&w, cp->as_section);
    } else if (cp->has_as || cp->nas_contacts) {
        jw_key(&w, "allstar"); jw_obj(&w);
        jw_kint(&w, "version", AS_VERSION);
        if (cp->as_client_id[0]) jw_kstr(&w, "client_id", cp->as_client_id);
        jw_key(&w, "contacts"); jw_arr(&w);
        for (int i = 0; i < cp->nas_contacts; i++) {
            const struct cp_as_contact *c = &cp->as_contacts[i];
            jw_obj(&w);
            jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name); jw_kstr(&w, "node", c->node);
            if (c->host[0]) jw_kstr(&w, "host", c->host);
            if (c->port) jw_kint(&w, "port", c->port);
            jw_members(&w, c->extra);
            jw_obj_end(&w);
        }
        if (cp->as_contacts_raw) jw_raw(&w, cp->as_contacts_raw);
        jw_arr_end(&w);
        jw_key(&w, "channels"); jw_arr(&w);
        for (int i = 0; i < cp->nmemories; i++) {
            const struct cp_memory *m = &cp->memories[i];
            if (strcmp(m->mode, "allstar")) continue;
            jw_obj(&w);
            jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name);
            if (m->server[0]) jw_kstr(&w, "server", m->server);
            jw_kstr(&w, "contact", m->contact);
            jw_members(&w, m->extra);
            jw_obj_end(&w);
        }
        if (cp->as_channels) jw_raw(&w, cp->as_channels);
        jw_arr_end(&w);
        jw_members(&w, cp->as_extra);
        jw_obj_end(&w);
    }
    jw_members(&w, cp->modes);
    jw_obj_end(&w);
    jw_members(&w, cp->extra);
    jw_obj_end(&w);
    if (jw_line(&w) < 0 || w.n > CP_FILE_MAX) { free(b); return -2; }

    char tmp[512], old[512];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    snprintf(old, sizeof old, "%s.old", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) { free(b); return -1; }
    int ok = fwrite(b, 1, w.n, f) == w.n;
    ok = fflush(f) == 0 && ok;
    fsync(fileno(f));
    ok = fclose(f) == 0 && ok;
    free(b);
    if (!ok) { unlink(tmp); return -1; }
    /* the one there becomes .old; with none there, the .old there is all that is kept, so it stays */
    if (access(path, F_OK) == 0) {
        unlink(old);
        if (link(path, old) < 0) { /* nothing kept: the save goes ahead */ }
    }
    return rename(tmp, path);
}

struct cp_server *cp_server(struct codeplug *cp, const char *id)
{
    for (int i = 0; i < cp->nservers; i++) if (!strcmp(cp->servers[i].id, id)) return &cp->servers[i];
    return NULL;
}

struct cp_device *cp_device(struct codeplug *cp, const char *id)
{
    for (int i = 0; i < cp->ndevices; i++) if (!strcmp(cp->devices[i].id, id)) return &cp->devices[i];
    return NULL;
}

struct cp_memory *cp_memory_number(struct codeplug *cp, int number)
{
    for (int i = 0; i < cp->nmemories; i++) if (cp->memories[i].number == number) return &cp->memories[i];
    return NULL;
}

const char *cp_codec_use(const struct codeplug *cp, const char *codec)
{
    for (int i = 0; i < CP_CODECS; i++) if (codec && !strcmp(codec, cp_codec_names[i])) return cp->codec_use[i];
    return "";
}

const struct cp_contact *cp_contact_find(const struct codeplug *cp, int kind, uint32_t dmr_id)
{
    for (int i = 0; i < cp->ncontacts; i++)
        if (cp->contacts[i].kind == kind && cp->contacts[i].dmr_id == dmr_id) return &cp->contacts[i];
    return NULL;
}

const struct cp_m17_contact *cp_m17_contact_find(const struct codeplug *cp, const char *callsign)
{
    for (int i = 0; i < cp->nm17_contacts; i++)
        if (!strcasecmp(cp->m17_contacts[i].callsign, callsign)) return &cp->m17_contacts[i];
    return NULL;
}

const struct cp_el_contact *cp_el_contact_find(const struct codeplug *cp, const char *callsign)
{
    for (int i = 0; i < cp->nel_contacts; i++)
        if (!strcasecmp(cp->el_contacts[i].callsign, callsign)) return &cp->el_contacts[i];
    return NULL;
}

const struct cp_as_contact *cp_as_contact_find(const struct codeplug *cp, const char *node)
{
    for (int i = 0; i < cp->nas_contacts; i++)
        if (!strcmp(cp->as_contacts[i].node, node)) return &cp->as_contacts[i];
    return NULL;
}

int cp_number_taken(const struct codeplug *cp, int number)
{
    return number_used(cp, number);
}

void cp_new_channel_id(const struct codeplug *cp, int number, char *out, int n)
{
    for (int k = 1;; k++) {
        int used = 0;
        if (k == 1) snprintf(out, (size_t)n, "ch-%d", number);
        else snprintf(out, (size_t)n, "ch-%d-%d", number, k);
        used = memory_by_id(cp, out) != NULL;
        for (int i = 0; i < cp->ntaken && !used; i++) used = !strcmp(cp->taken[i].id, out);
        if (!used) return;
    }
}
