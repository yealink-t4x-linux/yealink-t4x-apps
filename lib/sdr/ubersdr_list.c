/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ubersdr_list: UberSDR's receiver list, the sdr_ubersdr service's list
 * (sdr.h). Moved here from the UberSDR app's instances.c, unchanged.
 *
 * The public directory at instances.ubersdr.org answers with a JSON object
 * holding "count" and the array "instances". Each entry carries the callsign,
 * a name and location, the public URL (with host, port and TLS as separate
 * fields too), the distance and bearing from this phone, the load status and
 * the client limits. instances_parse walks that with libt48's small JSON
 * reader and fills an uber_list; entries with no usable http(s) public URL are
 * skipped, and the rest are sorted by distance so the nearest comes first.
 *
 * The name and location are shown in the phone's font, which is ASCII only,
 * so those two are reduced to printable ASCII (32 to 126) here: any other byte
 * becomes '?'. The fixed fields truncate rather than fail.
 *
 * instances_fetch caches the directory's answer for an hour: a cache younger
 * than that is read instead of the network, and a fresh answer is written back
 * best effort. The network is never read with the list's lock held; the lock
 * covers only the handover of the parsed array.
 *
 * instances_mine puts the receiver named in the settings at index 0, so the
 * UI can call it after a fetch without disturbing the rest of the list.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "sdr.h"

#define CACHE_MAX_AGE 3600      /* seconds a cached answer stays good for */

/* ---------- small helpers ---------- */

/* Printable ASCII only, in place: the phone's font has nothing else. */
static void printable_ascii(char *s)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 32 || c > 126)
            *s = '?';
    }
}

/* A string member of the object at o, into out, truncated. Sanitised when
 * the text is for the screen. Leaves out empty when the member is absent. */
static void member_str(const char *o, const char *e, const char *key,
                       char *out, size_t n, int on_screen)
{
    out[0] = 0;
    if (t48_json_str(t48_json_get(o, e, key), e, out, n) && on_screen)
        printable_ascii(out);
}

/* A number member, left at dflt when it is absent or not a number. */
static double member_num(const char *o, const char *e, const char *key, double dflt)
{
    double v;
    if (t48_json_num(t48_json_get(o, e, key), e, &v))
        return v;
    return dflt;
}

/* A count member: never negative, and clamped so a silly answer cannot
 * overflow the int. */
static int member_int(const char *o, const char *e, const char *key)
{
    double v = member_num(o, e, key, 0);

    if (v <= 0)
        return 0;
    if (v > 1000000000.0)
        return 1000000000;
    return (int)v;
}

/* The reason a fetch or a parse failed, for the UI, under the lock. */
static void set_error(uber_list *list, const char *msg)
{
    pthread_mutex_lock(&list->lock);
    snprintf(list->error, sizeof list->error, "%s", msg);
    pthread_mutex_unlock(&list->lock);
}

/* Split a base URL into a host, a port and whether TLS is on. A scheme of
 * http, https, ws or wss is understood; a bare host means http port 80.
 * 0 when there is no host, or the scheme is one this app cannot use. */
static int url_split(const char *url, char *host, size_t hostn, int *port, int *tls)
{
    const char *p = url, *h, *q;
    int t = 0, pt = 80;
    size_t len;

    if (!url || !*url)
        return 0;
    if (!strncasecmp(p, "https://", 8)) {
        p += 8;
        t = 1;
        pt = 443;
    } else if (!strncasecmp(p, "http://", 7)) {
        p += 7;
    } else if (!strncasecmp(p, "wss://", 6)) {
        p += 6;
        t = 1;
        pt = 443;
    } else if (!strncasecmp(p, "ws://", 5)) {
        p += 5;
    } else if (strstr(p, "://")) {
        return 0;
    }

    h = p;
    if (*p == '[') {
        p++;
        while (*p && *p != ']')
            p++;
        if (*p == ']')
            p++;
    } else {
        while (*p && *p != ':' && *p != '/' && *p != '?' && *p != '#')
            p++;
    }
    len = (size_t)(p - h);
    if (len == 0 || len >= hostn)
        return 0;
    memcpy(host, h, len);
    host[len] = 0;

    if (*p == ':') {
        long v = strtol(p + 1, (char **)&q, 10);
        if (q > p + 1 && v > 0 && v < 65536)
            pt = (int)v;
    }
    *port = pt;
    *tls = t;
    return 1;
}

/* The public URL as the app will use it: http or https, a host, no trailing
 * slash. */
static int url_usable(const char *url, char *host, size_t hostn, int *port, int *tls)
{
    if (!url)
        return 0;
    if (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0)
        return 0;
    return url_split(url, host, hostn, port, tls);
}

/* Copy a base URL, dropping a trailing slash. Bare hosts get http://. */
static void url_normalise(const char *in, char *out, size_t n)
{
    size_t len;

    if (strstr(in, "://"))
        snprintf(out, n, "%s", in);
    else
        snprintf(out, n, "http://%s", in);
    len = strlen(out);
    while (len > 0 && out[len - 1] == '/')
        out[--len] = 0;
}

static int cmp_distance(const void *a, const void *b)
{
    const uber_instance *x = a, *y = b;

    if (x->distance_km < y->distance_km)
        return -1;
    if (x->distance_km > y->distance_km)
        return 1;
    return strcmp(x->callsign, y->callsign);
}

/* ---------- parsing ---------- */

int instances_parse(const char *json, size_t len, uber_list *list)
{
    const char *e, *arr, *it;
    uber_instance *tmp = NULL;
    char *text = NULL;
    int n = 0, rc = -1;

    if (!list)
        return -1;

    pthread_mutex_lock(&list->lock);
    list->n = 0;
    list->done = 0;
    list->error[0] = 0;
    pthread_mutex_unlock(&list->lock);

    if (!json || !len) {
        set_error(list, "empty answer");
        return -1;
    }

    /* The reader works on NUL-terminated text and does not promise to respect
     * len for numbers, so give it a copy of our own. */
    text = malloc(len + 1);
    tmp = calloc(UBER_MAX_INSTANCES, sizeof *tmp);
    if (!text || !tmp) {
        set_error(list, "out of memory");
        goto out;
    }
    memcpy(text, json, len);
    text[len] = 0;
    e = text + len;

    arr = t48_json_get(text, e, "instances");
    if (!arr) {
        set_error(list, "no receiver list in the answer");
        goto out;
    }

    for (it = t48_json_first(arr, e); it && n < UBER_MAX_INSTANCES;
         it = t48_json_next(it, e)) {
        uber_instance *x = &tmp[n];
        char url[240], host[128], load[16];
        const char *v;
        double d;

        /* Skip an element that is not an object. */
        if (*it != '{')
            continue;

        x->port = 0;
        x->tls = 0;
        x->distance_km = member_num(it, e, "distance", 0);
        x->bearing = member_num(it, e, "bearing_degrees", 0);

        member_str(it, e, "public_url", url, sizeof url, 0);
        if (!url_usable(url, host, sizeof host, &x->port, &x->tls))
            continue;
        url_normalise(url, x->url, sizeof x->url);
        snprintf(x->host, sizeof x->host, "%s", host);

        /* The directory repeats the host, port and TLS: prefer those when
         * they are there, and derive the rest from the URL otherwise. */
        member_str(it, e, "host", host, sizeof host, 0);
        if (host[0])
            snprintf(x->host, sizeof x->host, "%s", host);
        d = member_num(it, e, "port", 0);
        if (d > 0 && d < 65536)
            x->port = (int)d;
        v = t48_json_get(it, e, "tls");
        if (v && (*v == 't' || *v == 'f'))
            x->tls = t48_json_true(v, e);

        /* A callsign is ASCII by nature; it is copied through unchanged. */
        member_str(it, e, "callsign", x->callsign, sizeof x->callsign, 0);
        member_str(it, e, "name", x->name, sizeof x->name, 1);
        member_str(it, e, "location", x->location, sizeof x->location, 1);
        member_str(it, e, "load_status", load, sizeof load, 0);
        x->load_ok = strcmp(load, "ok") == 0;
        x->available = member_int(it, e, "available_clients");
        x->max_clients = member_int(it, e, "max_clients");
        x->max_session = member_int(it, e, "max_session_time");
        x->mine = 0;
        n++;
    }

    qsort(tmp, (size_t)n, sizeof *tmp, cmp_distance);

    pthread_mutex_lock(&list->lock);
    memcpy(list->items, tmp, (size_t)n * sizeof *tmp);
    list->n = n;
    list->done = 1;
    list->error[0] = 0;
    pthread_mutex_unlock(&list->lock);
    rc = 0;

out:
    free(tmp);
    free(text);
    return rc;
}

/* ---------- the cache ---------- */

static int read_file(const char *path, char **out, size_t *len)
{
    FILE *f;
    long size;
    char *buf;

    *out = NULL;
    *len = 0;
    f = fopen(path, "rb");
    if (!f)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    buf = malloc((size_t)size + 1);
    if (!buf) {
        fclose(f);
        return -1;
    }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return -1;
    }
    buf[size] = 0;
    fclose(f);
    *out = buf;
    *len = (size_t)size;
    return 0;
}

static int cache_fresh(const char *path)
{
    struct stat st;
    long age;

    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return 0;
    age = (long)(time(NULL) - st.st_mtime);
    return age >= 0 && age < CACHE_MAX_AGE;
}

static void cache_write(const char *path, const char *body, size_t len)
{
    FILE *f = fopen(path, "wb");

    if (!f)
        return;
    if (fwrite(body, 1, len, f) != len) {
        fclose(f);
        return;
    }
    fclose(f);
}

/* ---------- fetching ---------- */

int instances_fetch(const char *directory, const char *cache, uber_list *list)
{
    char err[128] = "";
    char *body = NULL;
    size_t len = 0;
    int from_cache = 0, rc;

    if (!list || !directory || !*directory)
        return -1;

    pthread_mutex_lock(&list->lock);
    list->loading = 1;
    list->done = 0;
    list->error[0] = 0;
    pthread_mutex_unlock(&list->lock);

    if (cache && *cache && cache_fresh(cache) &&
        read_file(cache, &body, &len) == 0)
        from_cache = 1;

    if (!from_cache) {
        err[0] = 0;
        if (http_get(directory, &body, &len, err, sizeof err) != 0 ||
            !body || !len) {
            if (!err[0])
                snprintf(err, sizeof err, "cannot reach the directory");
            pthread_mutex_lock(&list->lock);
            list->loading = 0;
            snprintf(list->error, sizeof list->error, "%s", err);
            pthread_mutex_unlock(&list->lock);
            http_free(body);
            return -1;
        }
    }

    rc = instances_parse(body, len, list);
    if (!from_cache && cache && *cache && rc == 0)
        cache_write(cache, body, len);

    if (from_cache)
        free(body);
    else
        http_free(body);

    pthread_mutex_lock(&list->lock);
    list->loading = 0;
    if (rc != 0) {
        list->done = 0;
        if (!list->error[0])
            snprintf(list->error, sizeof list->error, "cannot read the receiver list");
    }
    pthread_mutex_unlock(&list->lock);
    return rc;
}

/* ---------- My receiver ---------- */

void instances_mine(uber_list *list, const char *url)
{
    uber_instance m;
    char host[128], base[240];
    int port = 0, tls = 0, n;

    if (!list || !url || !*url)
        return;

    url_normalise(url, base, sizeof base);
    if (!url_split(base, host, sizeof host, &port, &tls))
        return;

    memset(&m, 0, sizeof m);
    snprintf(m.name, sizeof m.name, "My receiver");
    snprintf(m.url, sizeof m.url, "%s", base);
    snprintf(m.host, sizeof m.host, "%s", host);
    m.port = port;
    m.tls = tls;
    m.load_ok = 1;
    m.mine = 1;

    pthread_mutex_lock(&list->lock);
    n = list->n;
    if (list->items[0].mine) {
        list->items[0] = m;
    } else {
        if (n < UBER_MAX_INSTANCES)
            n++;
        memmove(&list->items[1], &list->items[0],
                (size_t)(n - 1) * sizeof list->items[0]);
        list->items[0] = m;
        list->n = n;
    }
    pthread_mutex_unlock(&list->lock);
}
