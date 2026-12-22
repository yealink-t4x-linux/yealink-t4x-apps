// SPDX-License-Identifier: AGPL-3.0-or-later
/* camcfg: see camcfg.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "camcfg.h"
#include "t48.h"

#define FILE_MAX (64 * 1024)      /* the manifest lets each file be no bigger */

void camcfg_path(const char *dir, const char *name, char *out, size_t n)
{
    if (!dir) dir = getenv("T48_APP_DATA");
    snprintf(out, n, "%s/%s", dir && *dir ? dir : ".", name);
}

/* the whole file, NUL terminated, or NULL */
static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *b = malloc(FILE_MAX + 1);
    size_t n = b ? fread(b, 1, FILE_MAX, f) : 0;
    fclose(f);
    if (!b) return NULL;
    b[n] = 0;
    *len = n;
    return b;
}

static void str(const char *o, const char *e, const char *key, char *out, size_t n)
{
    if (!t48_json_str(t48_json_get(o, e, key), e, out, n)) out[0] = 0;
    /* no spaces either side: the page's boxes may leave them */
    size_t l = strlen(out), s = 0;
    while (l && (out[l - 1] == ' ' || out[l - 1] == '\t')) out[--l] = 0;
    while (out[s] == ' ' || out[s] == '\t') s++;
    if (s) memmove(out, out + s, l - s + 1);
}

static int num(const char *o, const char *e, const char *key, int def)
{
    double d;
    return t48_json_num(t48_json_get(o, e, key), e, &d) ? (int)d : def;
}

/* a list of strings as "a, b, c" */
static void list(const char *o, const char *e, const char *key, char *out, size_t n)
{
    out[0] = 0;
    const char *a = t48_json_get(o, e, key);
    if (a && *a == '"') { str(o, e, key, out, n); return; }   /* a string will do too */
    for (const char *v = t48_json_first(a, e); v; v = t48_json_next(v, e)) {
        char k[32];
        if (!t48_json_str(v, e, k, sizeof k) || !k[0]) continue;
        size_t l = strlen(out);
        snprintf(out + l, n - l, "%s%s", l ? ", " : "", k);
    }
}

static void fill_found(struct camcfg *c, const char *fc, const char *e)
{
    char login[16];
    c->found = t48_json_true(t48_json_get(fc, e, "ok"), e) ? 1 : -1;
    str(fc, e, "error", c->error, sizeof c->error);
    str(fc, e, "name", c->found_name, sizeof c->found_name);
    str(fc, e, "maker", c->maker, sizeof c->maker);
    str(fc, e, "model", c->model, sizeof c->model);
    str(fc, e, "onvif", c->f_onvif, sizeof c->f_onvif);
    str(fc, e, "picture", c->f_picture, sizeof c->f_picture);
    str(fc, e, "stream", c->f_stream, sizeof c->f_stream);
    str(fc, e, "picture_login", login, sizeof login);
    c->picture_query = !strcmp(login, "query");
}

/* a copy between two fields of one camera (snprintf may not be told they never overlap) */
static void cpy(char *d, size_t n, const char *s)
{
    size_t l = strlen(s);
    if (l >= n) l = n - 1;
    memmove(d, s, l);
    d[l] = 0;
}

/* what is used: the owner's, else found; an address that is itself the ONVIF one serves as it */
static void settle(struct camcfg *c)
{
    cpy(c->picture, sizeof c->picture, c->my_picture[0] ? c->my_picture : c->f_picture);
    cpy(c->stream, sizeof c->stream, c->my_stream[0] ? c->my_stream : c->f_stream);
    if (c->my_onvif[0]) cpy(c->onvif, sizeof c->onvif, c->my_onvif);
    else if (c->f_onvif[0]) cpy(c->onvif, sizeof c->onvif, c->f_onvif);
    else if (!strncmp(c->address, "http://", 7)) cpy(c->onvif, sizeof c->onvif, c->address);
    else c->onvif[0] = 0;
    if (c->my_picture[0]) c->picture_query = 0;   /* the owner's own: as they wrote it */
    const char *nm = c->name[0] ? c->name : c->found_name[0] ? c->found_name : c->model;
    if (*nm) cpy(c->shown_name, sizeof c->shown_name, nm);
    else snprintf(c->shown_name, sizeof c->shown_name, "Camera %d", c->num);
}

int camcfg_load(const char *dir, struct camcfg_all *all)
{
    char path[600];
    size_t len = 0;
    memset(all, 0, sizeof *all);
    camcfg_path(dir, "cameras.json", path, sizeof path);
    char *b = slurp(path, &len);
    int r = 0;
    if (b) {
        const char *e = b + len, *cams = t48_json_get(b, e, "cameras");
        all->scan = num(b, e, "scan", 0);
        if (!cams || *cams != '[') r = -1;
        int k = 0;
        for (const char *v = t48_json_first(cams, e); v && all->n < CAM_MAX; v = t48_json_next(v, e)) {
            k++;
            if (*v != '{') continue;
            struct camcfg *c = &all->cam[all->n];
            c->num = k;
            str(v, e, "name", c->name, sizeof c->name);
            str(v, e, "address", c->address, sizeof c->address);
            str(v, e, "username", c->user, sizeof c->user);
            if (!t48_json_str(t48_json_get(v, e, "password"), e, c->pass, sizeof c->pass)) c->pass[0] = 0;   /* as it is: spaces count */
            const char *t = t48_json_get(v, e, "tiles");
            c->tiles = !t || t48_json_true(t, e);
            list(v, e, "alerts", c->alerts, sizeof c->alerts);
            list(v, e, "urgent", c->urgent, sizeof c->urgent);
            str(v, e, "picture", c->my_picture, sizeof c->my_picture);
            str(v, e, "stream", c->my_stream, sizeof c->my_stream);
            str(v, e, "onvif", c->my_onvif, sizeof c->my_onvif);
            if (!c->address[0] && !c->my_picture[0] && !c->my_stream[0] && !c->my_onvif[0]) continue;   /* an empty row */
            all->n++;
        }
        free(b);
    }
    camcfg_path(dir, "found.json", path, sizeof path);
    if ((b = slurp(path, &len))) {
        const char *e = b + len;
        all->found_scan = num(b, e, "scan", 0);
        double d;
        if (t48_json_num(t48_json_get(b, e, "scanned"), e, &d)) all->scanned = (long long)d;
        for (const char *v = t48_json_first(t48_json_get(b, e, "found"), e); v && all->nfound < FOUND_MAX; v = t48_json_next(v, e)) {
            struct found_cam *f = &all->found[all->nfound];
            str(v, e, "host", f->host, sizeof f->host);
            str(v, e, "onvif", f->onvif, sizeof f->onvif);
            str(v, e, "name", f->name, sizeof f->name);
            str(v, e, "model", f->model, sizeof f->model);
            if (f->host[0]) all->nfound++;
        }
        for (const char *v = t48_json_first(t48_json_get(b, e, "cameras"), e); v; v = t48_json_next(v, e)) {
            char addr[128], user[64];
            str(v, e, "address", addr, sizeof addr);
            str(v, e, "username", user, sizeof user);
            for (int i = 0; i < all->n; i++) {
                struct camcfg *c = &all->cam[i];
                if (!c->found && c->address[0] && !strcmp(c->address, addr) && !strcmp(c->user, user)) fill_found(c, v, e);
            }
        }
        free(b);
    }
    for (int i = 0; i < all->n; i++) settle(&all->cam[i]);
    return r;
}

static void escape(char *out, size_t n, const char *s)
{
    size_t k = 0;
    for (; *s && k + 4 < n; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || strchr("-._~", ch)) out[k++] = (char)ch;
        else k += (size_t)snprintf(out + k, n - k, "%%%02X", ch);
    }
    out[k] = 0;
}

void camcfg_with_login(const struct camcfg *c, const char *url, int query, char *out, size_t n)
{
    const char *sch = strstr(url, "://");
    char u[200], p[200];
    if (!c->user[0] || !sch || !strncmp(url, "file://", 7)) { snprintf(out, n, "%s", url); return; }
    escape(u, sizeof u, c->user);
    escape(p, sizeof p, c->pass);
    if (query) {
        if (strstr(url, "user=")) snprintf(out, n, "%s", url);
        else snprintf(out, n, "%s%suser=%s&password=%s", url, strchr(url, '?') ? "&" : "?", u, p);
        return;
    }
    const char *host = sch + 3;
    size_t alen = strcspn(host, "/?#");
    if (memchr(host, '@', alen)) { snprintf(out, n, "%s", url); return; }   /* it has a login of its own */
    snprintf(out, n, "%.*s%s%s%s@%s", (int)(host - url), url, u, c->pass[0] ? ":" : "", c->pass[0] ? p : "", host);
}

void camcfg_json_str(char *out, size_t n, const char *s)
{
    size_t k = 0;
    if (n < 3) { if (n) out[0] = 0; return; }
    out[k++] = '"';
    for (; *s && k + 8 < n; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') { out[k++] = '\\'; out[k++] = (char)ch; }
        else if (ch < 0x20) k += (size_t)snprintf(out + k, n - k, "\\u%04x", ch);
        else out[k++] = (char)ch;
    }
    out[k++] = '"';
    out[k] = 0;
}

int camcfg_save_found(const char *dir, const struct camcfg_all *all)
{
    char path[600], tmp[620], a[400], b[400], c2[400], d[400];
    camcfg_path(dir, "found.json", path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.part", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "{\n  \"version\": 1,\n  \"scan\": %d,\n  \"scanned\": %lld,\n  \"found\": [", all->found_scan, all->scanned);
    for (int i = 0; i < all->nfound; i++) {
        const struct found_cam *x = &all->found[i];
        camcfg_json_str(a, sizeof a, x->host);
        camcfg_json_str(b, sizeof b, x->onvif);
        camcfg_json_str(c2, sizeof c2, x->name);
        camcfg_json_str(d, sizeof d, x->model);
        fprintf(f, "%s\n    {\"host\": %s, \"onvif\": %s, \"name\": %s, \"model\": %s}", i ? "," : "", a, b, c2, d);
    }
    fprintf(f, "\n  ],\n  \"cameras\": [");
    int first = 1;
    for (int i = 0; i < all->n; i++) {
        const struct camcfg *c = &all->cam[i];
        if (!c->found) continue;
        camcfg_json_str(a, sizeof a, c->address);
        camcfg_json_str(b, sizeof b, c->user);
        fprintf(f, "%s\n    {\"address\": %s, \"username\": %s, \"ok\": %s", first ? "" : ",", a, b, c->found > 0 ? "true" : "false");
        first = 0;
        const char *keys[] = {"error", "name", "maker", "model", "onvif", "picture", "stream"};
        const char *vals[] = {c->error, c->found_name, c->maker, c->model, c->f_onvif, c->f_picture, c->f_stream};
        for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) {
            if (!vals[k][0]) continue;
            camcfg_json_str(a, sizeof a, vals[k]);
            fprintf(f, ", \"%s\": %s", keys[k], a);
        }
        if (c->f_picture[0]) fprintf(f, ", \"picture_login\": \"%s\"", c->picture_query ? "query" : "http");
        fprintf(f, "}");
    }
    fprintf(f, "\n  ]\n}\n");
    if (fclose(f) != 0) { unlink(tmp); return -1; }
    return rename(tmp, path);
}
