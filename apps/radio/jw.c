// SPDX-License-Identifier: AGPL-3.0-or-later
/* jw: JSON in and out of buffers. See jw.h. */
#include <stdio.h>
#include <string.h>
#include "jw.h"
#include "t48.h"

void jw_init(struct jw *w, char *buf, size_t cap)
{
    w->b = buf; w->cap = cap; w->n = 0; w->depth = 0; w->err = 0; w->after_key = 0;
    w->first[0] = 1;
    if (cap) buf[0] = 0;
}

static void put(struct jw *w, const char *s, size_t n)
{
    if (w->err || w->n + n + 2 > w->cap) { w->err = 1; return; }
    memcpy(w->b + w->n, s, n);
    w->n += n;
    w->b[w->n] = 0;
}

static void putc_(struct jw *w, char c) { put(w, &c, 1); }

/* before a value or a key */
static void sep(struct jw *w)
{
    if (w->after_key) { w->after_key = 0; return; }
    if (!w->first[w->depth]) putc_(w, ',');
    w->first[w->depth] = 0;
}

static void open_(struct jw *w, char c)
{
    sep(w);
    putc_(w, c);
    if (w->depth + 1 < (int)sizeof w->first) w->depth++;
    else w->err = 1;
    w->first[w->depth] = 1;
}

static void close_(struct jw *w, char c)
{
    putc_(w, c);
    if (w->depth > 0) w->depth--;
}

void jw_obj(struct jw *w) { open_(w, '{'); }
void jw_obj_end(struct jw *w) { close_(w, '}'); }
void jw_arr(struct jw *w) { open_(w, '['); }
void jw_arr_end(struct jw *w) { close_(w, ']'); }

static void quoted(struct jw *w, const char *s)
{
    putc_(w, '"');
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        char esc[8];
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; put(w, esc, 2); }
        else if (c < 0x20 || c >= 0x7f) { snprintf(esc, sizeof esc, "\\u%04x", c); put(w, esc, 6); }
        else putc_(w, (char)c);
    }
    putc_(w, '"');
}

void jw_key(struct jw *w, const char *k)
{
    sep(w);
    quoted(w, k);
    putc_(w, ':');
    w->after_key = 1;
}

void jw_str(struct jw *w, const char *s) { sep(w); quoted(w, s); }

void jw_int(struct jw *w, long long v)
{
    char t[24];
    int n = snprintf(t, sizeof t, "%lld", v);
    sep(w);
    put(w, t, (size_t)n);
}

void jw_bool(struct jw *w, int v) { sep(w); put(w, v ? "true" : "false", v ? 4 : 5); }
void jw_null(struct jw *w) { sep(w); put(w, "null", 4); }
void jw_raw(struct jw *w, const char *json) { sep(w); put(w, json, strlen(json)); }
void jw_kstr(struct jw *w, const char *k, const char *s) { jw_key(w, k); jw_str(w, s); }
void jw_kint(struct jw *w, const char *k, long long v) { jw_key(w, k); jw_int(w, v); }
void jw_kbool(struct jw *w, const char *k, int v) { jw_key(w, k); jw_bool(w, v); }

int jw_line(struct jw *w)
{
    if (w->err || w->n + 2 > w->cap) return -1;
    w->b[w->n++] = '\n';
    w->b[w->n] = 0;
    return (int)w->n;
}

int jr_str(const char *o, const char *e, const char *key, char *out, size_t n)
{
    return t48_json_str(t48_json_get(o, e, key), e, out, n);
}

int jr_int(const char *o, const char *e, const char *key, long long *v)
{
    double d;
    if (!t48_json_num(t48_json_get(o, e, key), e, &d)) return 0;
    *v = (long long)d;
    return 1;
}

long long jr_int_or(const char *o, const char *e, const char *key, long long def)
{
    long long v;
    return jr_int(o, e, key, &v) ? v : def;
}

int jr_bool_or(const char *o, const char *e, const char *key, int def)
{
    const char *v = t48_json_get(o, e, key);
    if (!v) return def;
    if (t48_json_true(v, e)) return 1;
    if (e - v >= 5 && !memcmp(v, "false", 5)) return 0;
    return def;
}

int jr_is_null(const char *v, const char *e) { return v && e - v >= 4 && !memcmp(v, "null", 4); }
