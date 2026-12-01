// SPDX-License-Identifier: AGPL-3.0-or-later
/* codeplug: read and write the code plug. See codeplug.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "codeplug.h"
#include "jw.h"
#include "t48.h"

#define FORMAT "radio-codeplug"
#define VERSION 1

static void copy(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src ? src : "");
}

static void add_contact(struct codeplug *cp, const char *id, const char *name, int kind, uint32_t dmr_id)
{
    if (cp->ncontacts >= CP_CONTACTS) return;
    struct cp_contact *c = &cp->contacts[cp->ncontacts++];
    copy(c->id, sizeof c->id, id);
    copy(c->name, sizeof c->name, name);
    c->kind = kind;
    c->dmr_id = dmr_id;
}

static void add_memory(struct codeplug *cp, int number, const char *name, uint32_t tg, int slot)
{
    if (cp->nmemories >= CP_MEMORIES) return;
    struct cp_memory *m = &cp->memories[cp->nmemories++];
    memset(m, 0, sizeof *m);
    snprintf(m->id, sizeof m->id, "m%d", number);
    m->number = number;
    copy(m->name, sizeof m->name, name);
    copy(m->mode, sizeof m->mode, "dmr");
    m->kind = CP_GROUP;
    m->dmr_id = tg;
    m->slot = slot;
}

void cp_default(struct codeplug *cp)
{
    memset(cp, 0, sizeof *cp);
    copy(cp->callsign, sizeof cp->callsign, "N0CALL");
    cp->dmr_id = 1234567;
    cp->tx_timeout = 180;
    copy(cp->tx_audio, sizeof cp->tx_audio, "mic");
    cp->memory = 1;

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
    add_memory(cp, 1, "Parrot", 9990, 2);
    add_memory(cp, 2, "Local", 9, 2);
    add_memory(cp, 3, "UK Wide", 2350, 2);
    add_memory(cp, 4, "Worldwide", 91, 1);
}

/* ---------- reading ---------- */

static void read_contact_value(const char *v, const char *e, const struct codeplug *cp, int *kind, uint32_t *dmr_id)
{
    char s[CP_ID], k[16];
    if (t48_json_str(v, e, s, sizeof s)) {   /* a contact's id */
        for (int i = 0; i < cp->ncontacts; i++)
            if (!strcmp(cp->contacts[i].id, s)) { *kind = cp->contacts[i].kind; *dmr_id = cp->contacts[i].dmr_id; return; }
        return;
    }
    if (jr_str(v, e, "kind", k, sizeof k)) *kind = !strcmp(k, "private") ? CP_PRIVATE : CP_GROUP;
    *dmr_id = (uint32_t)jr_int_or(v, e, "dmr_id", *dmr_id);
}

int cp_load(struct codeplug *cp, const char *path, char *err, int errn)
{
    FILE *f = fopen(path, "rb");
    cp_default(cp);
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
    if (!jr_str(b, e, "format", s, sizeof s) || strcmp(s, FORMAT)) {
        free(b); snprintf(err, (size_t)errn, "not a code plug"); return -1;
    }
    if (jr_int_or(b, e, "version", 0) > VERSION) {
        free(b); snprintf(err, (size_t)errn, "code plug is from a newer version"); return -1;
    }
    struct codeplug *n = calloc(1, sizeof *n);
    copy(n->tx_audio, sizeof n->tx_audio, "mic");
    const char *st = t48_json_get(b, e, "station");
    jr_str(st, e, "callsign", n->callsign, sizeof n->callsign);
    n->dmr_id = (uint32_t)jr_int_or(st, e, "dmr_id", 0);
    const char *set = t48_json_get(b, e, "settings");
    n->tx_timeout = (int)jr_int_or(set, e, "tx_timeout", 180);
    if (n->tx_timeout < 1 || n->tx_timeout > 600) n->tx_timeout = 180;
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
    for (const char *v = t48_json_first(t48_json_get(b, e, "devices"), e); v && n->ndevices < CP_DEVICES; v = t48_json_next(v, e)) {
        struct cp_device *x = &n->devices[n->ndevices++];
        jr_str(v, e, "id", x->id, sizeof x->id);
        jr_str(v, e, "name", x->name, sizeof x->name);
        jr_str(v, e, "module", x->module, sizeof x->module);
        jr_str(v, e, "server", x->server, sizeof x->server);
        const char *c = t48_json_get(v, e, "connection");
        jr_str(c, e, "type", x->conn, sizeof x->conn);
        x->vid = (unsigned)jr_int_or(c, e, "vid", 0);
        x->pid = (unsigned)jr_int_or(c, e, "pid", 0);
        jr_str(c, e, "product", x->product, sizeof x->product);
    }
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
        jr_str(v, e, "id", x->id, sizeof x->id);
        x->number = (int)jr_int_or(v, e, "number", 0);
        jr_str(v, e, "name", x->name, sizeof x->name);
        jr_str(v, e, "mode", x->mode, sizeof x->mode);
        const char *vals = t48_json_get(v, e, "values");
        jr_str(vals, e, "server", x->server, sizeof x->server);
        x->kind = CP_GROUP;
        read_contact_value(t48_json_get(vals, e, "contact"), e, n, &x->kind, &x->dmr_id);
        x->slot = (int)jr_int_or(vals, e, "slot", 1);
        if (x->number > 0) n->nmemories++;   /* a memory has a number, or it is not one */
    }
    free(b);
    *cp = *n;
    free(n);
    return 0;
}

/* ---------- writing ---------- */

int cp_save(const struct codeplug *cp, const char *path)
{
    size_t cap = CP_FILE_MAX + 1;   /* the file, and the zero jw puts after it */
    char *b = malloc(cap);
    if (!b) return -1;
    struct jw w;
    jw_init(&w, b, cap);
    jw_obj(&w);
    jw_kstr(&w, "format", FORMAT);
    jw_kint(&w, "version", VERSION);
    jw_key(&w, "station"); jw_obj(&w);
    jw_kstr(&w, "callsign", cp->callsign);
    jw_kint(&w, "dmr_id", cp->dmr_id);
    jw_obj_end(&w);
    jw_key(&w, "settings"); jw_obj(&w);
    jw_kint(&w, "tx_timeout", cp->tx_timeout);
    jw_kstr(&w, "tx_audio", cp->tx_audio);
    jw_kint(&w, "memory", cp->memory);
    jw_obj_end(&w);
    jw_key(&w, "devices"); jw_arr(&w);
    for (int i = 0; i < cp->ndevices; i++) {
        const struct cp_device *d = &cp->devices[i];
        jw_obj(&w);
        jw_kstr(&w, "id", d->id); jw_kstr(&w, "name", d->name); jw_kstr(&w, "module", d->module);
        if (d->server[0]) jw_kstr(&w, "server", d->server);
        if (d->conn[0]) {
            jw_key(&w, "connection"); jw_obj(&w);
            jw_kstr(&w, "type", d->conn);
            if (d->vid) jw_kint(&w, "vid", d->vid);
            if (d->pid) jw_kint(&w, "pid", d->pid);
            if (d->product[0]) jw_kstr(&w, "product", d->product);
            jw_obj_end(&w);
        }
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_key(&w, "servers"); jw_arr(&w);
    for (int i = 0; i < cp->nservers; i++) {
        const struct cp_server *s = &cp->servers[i];
        jw_obj(&w);
        jw_kstr(&w, "id", s->id); jw_kstr(&w, "name", s->name); jw_kstr(&w, "module", s->module);
        jw_kstr(&w, "host", s->host); jw_kint(&w, "port", s->port); jw_kstr(&w, "password", s->password);
        jw_key(&w, "values"); jw_obj(&w);
        if (s->options[0]) jw_kstr(&w, "options", s->options);
        jw_obj_end(&w);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_key(&w, "contacts"); jw_arr(&w);
    for (int i = 0; i < cp->ncontacts; i++) {
        const struct cp_contact *c = &cp->contacts[i];
        jw_obj(&w);
        jw_kstr(&w, "id", c->id); jw_kstr(&w, "name", c->name);
        jw_key(&w, "dmr"); jw_obj(&w);
        jw_kstr(&w, "kind", c->kind == CP_PRIVATE ? "private" : "group");
        jw_kint(&w, "dmr_id", c->dmr_id);
        jw_obj_end(&w);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_key(&w, "memories"); jw_arr(&w);
    for (int i = 0; i < cp->nmemories; i++) {
        const struct cp_memory *m = &cp->memories[i];
        jw_obj(&w);
        jw_kstr(&w, "id", m->id); jw_kint(&w, "number", m->number); jw_kstr(&w, "name", m->name); jw_kstr(&w, "mode", m->mode);
        jw_key(&w, "values"); jw_obj(&w);
        if (m->server[0]) jw_kstr(&w, "server", m->server);
        jw_key(&w, "contact"); jw_obj(&w);
        jw_kstr(&w, "kind", m->kind == CP_PRIVATE ? "private" : "group");
        jw_kint(&w, "dmr_id", m->dmr_id);
        jw_obj_end(&w);
        jw_kint(&w, "slot", m->slot);
        jw_obj_end(&w);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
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
    unlink(old);
    if (link(path, old) < 0) { /* no old file: nothing to keep */ }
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

const struct cp_contact *cp_contact_find(const struct codeplug *cp, int kind, uint32_t dmr_id)
{
    for (int i = 0; i < cp->ncontacts; i++)
        if (cp->contacts[i].kind == kind && cp->contacts[i].dmr_id == dmr_id) return &cp->contacts[i];
    return NULL;
}
