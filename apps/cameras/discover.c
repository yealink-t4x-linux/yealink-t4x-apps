// SPDX-License-Identifier: AGPL-3.0-or-later
/* discover: see discover.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "discover.h"
#include "fetch.h"
#include "onvif.h"
#include "t48.h"
#include "wsd.h"

#define WSD_MS 2500

const char *discover_who = "cctv";

/* one whole line to the log, as other threads write too */
__attribute__((format(printf, 1, 2))) static void say(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    int n = snprintf(b, sizeof b, "%s: ", discover_who);
    vsnprintf(b + n, sizeof b - (size_t)n, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s", b);
}

static int wanted(const struct camcfg *c, int retry, int again)
{
    if (!c->address[0]) return 0;   /* the owner gave the addresses themselves */
    return again || !c->found || (retry && c->found < 0);
}

int discover_needed(const struct camcfg_all *all, int retry)
{
    int again = all->scan != all->found_scan;
    for (int i = 0; i < all->n; i++)
        if (wanted(&all->cam[i], retry, again)) return 1;
    return again;
}

/* the host, and a port if the address has one */
static void split(const char *address, char *host, size_t hn, char *port, size_t pn)
{
    const char *h = address;
    if (strstr(h, "://")) h = strstr(h, "://") + 3;
    const char *at = strchr(h, '@');
    size_t alen = strcspn(h, "/?#");
    if (at && (size_t)(at - h) < alen) { alen -= (size_t)(at + 1 - h); h = at + 1; }
    const char *colon = h[0] == '[' ? NULL : memchr(h, ':', alen);
    snprintf(host, hn, "%.*s", (int)(colon ? (size_t)(colon - h) : alen), h);
    if (colon) snprintf(port, pn, "%.*s", (int)(alen - (size_t)(colon + 1 - h)), colon + 1);
    else port[0] = 0;
}

/* does this address give a JPEG, with the camera's login? */
static int picture_ok(const struct camcfg *c, const char *url, int query, char *err, size_t errn)
{
    char full[700];
    camcfg_with_login(c, url, query, full, sizeof full);
    fetcher *f = fetch_new(full);
    if (!f) { snprintf(err, errn, "Out of memory"); return 0; }
    unsigned char *b;
    size_t len;
    int ok = fetch_get(f, &b, &len, err, errn) == 0 && len > 2 && b[0] == 0xFF && b[1] == 0xD8;
    if (!ok && !err[0]) snprintf(err, errn, "Not a JPEG");
    fetch_free(f);
    return ok;
}

/* the picture: a Reolink's own Snap, at the stream's size; any other's as it gave it, then over https */
static void find_picture(struct camcfg *c, const struct onvif_media *m, const char *host)
{
    char try[4][320], err[96] = "";
    int query[4] = {0}, n = 0;
    c->f_picture[0] = 0;
    c->picture_query = 0;
    const char *snap = m->snapshot;
    if (strcasestr(m->maker, "reolink")) {
        int w = m->width > 0 ? m->width : 640, h = m->height > 0 ? m->height : 360;
        char hp[160] = "";   /* the snapshot's host and port, for plain http */
        if (!strncmp(snap, "http://", 7)) snprintf(hp, sizeof hp, "%.*s", (int)strcspn(snap + 7, "/?#"), snap + 7);
        else snprintf(hp, sizeof hp, "%s", host);
        snprintf(try[n], sizeof try[n], "https://%s/cgi-bin/api.cgi?cmd=Snap&channel=0&rs=cctv&width=%d&height=%d", host, w, h);
        query[n++] = 1;
        snprintf(try[n], sizeof try[n], "http://%s/cgi-bin/api.cgi?cmd=Snap&channel=0&rs=cctv&width=%d&height=%d", hp, w, h);
        query[n++] = 1;
    }
    if (*snap) {
        snprintf(try[n++], sizeof try[0], "%s", snap);
        if (!strncmp(snap, "http://", 7)) {   /* the same over https, on its usual port */
            const char *rest = snap + 7 + strcspn(snap + 7, "/?#");
            snprintf(try[n++], sizeof try[0], "https://%s%s", host, rest);
        }
    }
    for (int i = 0; i < n; i++) {
        err[0] = 0;
        if (picture_ok(c, try[i], query[i], err, sizeof err)) {
            snprintf(c->f_picture, sizeof c->f_picture, "%s", try[i]);
            c->picture_query = query[i];
            say("%s: pictures from %.*s\n", c->address, (int)strcspn(try[i], "?"), try[i]);
            return;
        }
        say("%s: no picture from %.*s: %s\n", c->address, (int)strcspn(try[i], "?"), try[i], err);
    }
    snprintf(c->error, sizeof c->error, n ? "No picture: %s" : "No picture address", err);
}

/* A Reolink's own name for itself (its API's GetDevName), from the same place as its picture */
static void reolink_name(struct camcfg *c)
{
    if (!c->picture_query || !c->f_picture[0]) return;
    char url[400], full[700], err[96];
    snprintf(url, sizeof url, "%.*s?cmd=GetDevName&channel=0", (int)strcspn(c->f_picture, "?"), c->f_picture);
    camcfg_with_login(c, url, 1, full, sizeof full);
    fetcher *f = fetch_new(full);
    unsigned char *b;
    size_t len;
    if (f && fetch_text(f, &b, &len, err, sizeof err) == 0) {
        const char *e = (const char *)b + len;
        const char *v = t48_json_get(t48_json_get(t48_json_get(t48_json_first((const char *)b, e), e, "value"), e, "DevName"), e, "name");
        char name[64];
        if (t48_json_str(v, e, name, sizeof name) && name[0]) snprintf(c->found_name, sizeof c->found_name, "%s", name);
    }
    fetch_free(f);
}

/* one camera: 0 found, -1 not (why in c->error) */
static int discover_one(struct camcfg *c, const struct camcfg_all *all, volatile int *stop)
{
    char host[128], port[16], base[256], url[600], err[96] = "";
    const char *tried[4];
    int nt = 0;
    split(c->address, host, sizeof host, port, sizeof port);
    c->error[0] = c->found_name[0] = c->maker[0] = c->model[0] = 0;
    c->f_onvif[0] = c->f_picture[0] = c->f_stream[0] = 0;
    for (int i = 0; i < all->nfound; i++)
        if (!strcmp(all->found[i].host, host)) snprintf(c->found_name, sizeof c->found_name, "%s", all->found[i].name);
    /* where ONVIF is */
    static const char *const ports[] = {"8000", "80", "2020"};
    char cands[4][256];
    if (!strncmp(c->address, "http://", 7)) snprintf(cands[nt++], sizeof cands[0], "%s", c->address);
    else {
        for (int i = 0; i < all->nfound && !port[0]; i++)
            if (!strcmp(all->found[i].host, host)) snprintf(cands[nt++], sizeof cands[0], "%s", all->found[i].onvif);
        if (port[0]) snprintf(cands[nt++], sizeof cands[0], "http://%s:%s/onvif/device_service", host, port);
        else if (!nt)
            for (int i = 0; i < 3; i++) snprintf(cands[nt++], sizeof cands[0], "http://%s:%s/onvif/device_service", host, ports[i]);
    }
    base[0] = 0;
    for (int i = 0; i < nt && !(stop && *stop); i++) {
        tried[i] = cands[i];
        onvif_cam *oc = onvif_new(cands[i]);
        if (!oc) continue;
        int ok = onvif_hello(oc, err, sizeof err) == 0;
        onvif_free(oc);
        if (ok) { snprintf(base, sizeof base, "%s", cands[i]); break; }
    }
    (void)tried;
    if (!base[0]) {
        snprintf(c->error, sizeof c->error, "No ONVIF at %s%s", host, nt > 1 ? " (ports 8000, 80, 2020)" : "");
        return -1;
    }
    snprintf(c->f_onvif, sizeof c->f_onvif, "%s", base);
    camcfg_with_login(c, base, 0, url, sizeof url);
    onvif_cam *oc = onvif_new(url);
    struct onvif_media m;
    int r = oc ? onvif_media(oc, &m, err, sizeof err) : -1;
    onvif_free(oc);
    if (r < 0) {
        snprintf(c->error, sizeof c->error, "%s", strstr(err, "refused the login") ? "The camera refused the login" : err);
        return -1;
    }
    snprintf(c->maker, sizeof c->maker, "%s", m.maker);
    snprintf(c->model, sizeof c->model, "%s", m.model);
    snprintf(c->f_stream, sizeof c->f_stream, "%s", m.stream);
    say("%s: %s %s, stream %d x %d%s\n", c->address, m.maker, m.model, m.width, m.height, m.events ? ", events" : "");
    find_picture(c, &m, host);
    reolink_name(c);
    return 0;
}

int discover_run(const char *dir, struct camcfg_all *all, int scan, int retry, volatile int *stop)
{
    int again = all->scan != all->found_scan, changed = 0;
    if (scan || again) {
        struct found_cam f[FOUND_MAX];
        int n = wsd_probe(WSD_MS, f, FOUND_MAX);
        if (n >= 0) {
            memcpy(all->found, f, sizeof f[0] * (size_t)n);
            all->nfound = n;
            all->scanned = (long long)time(NULL);
            changed = 1;
            say("%d camera%s answered WS-Discovery\n", n, n == 1 ? "" : "s");
        }
    }
    for (int i = 0; i < all->n && !(stop && *stop); i++) {
        struct camcfg *c = &all->cam[i];
        if (!wanted(c, retry, again)) continue;
        c->found = discover_one(c, all, stop) == 0 ? 1 : -1;
        if (c->found < 0) say("%s: %s\n", c->address, c->error);
        changed = 1;
    }
    if (stop && *stop) return 0;
    if (again) { all->found_scan = all->scan; changed = 1; say("looked again (scan %d)\n", all->scan); }
    if (changed && camcfg_save_found(dir, all) < 0) say("cannot write found.json\n");
    return changed;
}
