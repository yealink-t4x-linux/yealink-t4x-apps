// SPDX-License-Identifier: AGPL-3.0-or-later
/* jw: JSON in and out of buffers. See jw.h. */
#include <stdio.h>
#include <stdlib.h>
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
        /* control characters escaped; UTF-8 (bytes from 0x80) goes as it is, as JSON allows: escaping
         * each byte would make "Zürich" into four characters that are not it */
        else if (c < 0x20 || c == 0x7f) { snprintf(esc, sizeof esc, "\\u%04x", c); put(w, esc, 6); }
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

void jw_members(struct jw *w, const char *members)
{
    if (!members || !*members) return;
    if (w->after_key) { w->err = 1; return; }
    if (!w->first[w->depth]) putc_(w, ',');
    w->first[w->depth] = 0;
    put(w, members, strlen(members));
}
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

/* ---------- the members of an object, as text ---------- */

static const char *ws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

static const char *skip_str(const char *p, const char *e)   /* p at the opening quote; past the closing one */
{
    for (p++; p < e; p++) {
        if (*p == '\\') { p++; continue; }
        if (*p == '"') return p + 1;
    }
    return NULL;
}

/* past one value, or NULL if it is cut short */
static const char *skip_value(const char *p, const char *e)
{
    p = ws(p, e);
    if (p >= e) return NULL;
    if (*p == '"') return skip_str(p, e);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        for (; p < e; p++) {
            if (*p == '"') { p = skip_str(p, e); if (!p) return NULL; p--; continue; }
            if (*p == '{' || *p == '[') depth++;
            else if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
        }
        return NULL;
    }
    while (p < e && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') p++;
    return p;
}

int jr_each(const char *o, const char *e, int (*fn)(const char *key, size_t kn, const char *v, const char *ve, void *arg), void *arg)
{
    o = o ? ws(o, e) : NULL;
    if (!o || o >= e || *o != '{') return -1;
    const char *p = ws(o + 1, e);
    if (p < e && *p == '}') return 0;
    while (p < e) {
        if (*p != '"') return -1;
        const char *ke = skip_str(p, e);
        if (!ke) return -1;
        const char *c = ws(ke, e);
        if (c >= e || *c != ':') return -1;
        const char *v = ws(c + 1, e), *ve = skip_value(v, e);
        if (!ve) return -1;
        if (fn(p + 1, (size_t)(ke - p - 2), v, ve, arg)) return 1;
        p = ws(ve, e);
        if (p < e && *p == ',') { p = ws(p + 1, e); continue; }
        return p < e && *p == '}' ? 0 : -1;
    }
    return -1;
}

struct extra { const char *const *known; char *out; size_t n, cap; int bad; };

static int add_extra(const char *key, size_t kn, const char *v, const char *ve, void *arg)
{
    struct extra *x = arg;
    for (const char *const *k = x->known; k && *k; k++)
        if (strlen(*k) == kn && !memcmp(*k, key, kn)) return 0;
    size_t add = kn + 3 + (size_t)(ve - v) + 1;   /* "key": value, and a comma */
    if (x->n + add + 1 > x->cap) {
        size_t cap = (x->n + add + 1) * 2;
        char *o = realloc(x->out, cap);
        if (!o) { x->bad = 1; return 1; }
        x->out = o;
        x->cap = cap;
    }
    x->n += (size_t)snprintf(x->out + x->n, x->cap - x->n, "%s\"%.*s\":%.*s", x->n ? "," : "", (int)kn, key, (int)(ve - v), v);
    return 0;
}

char *jr_extra(const char *o, const char *e, const char *const known[])
{
    struct extra x = {known, NULL, 0, 0, 0};
    if (jr_each(o, e, add_extra, &x) < 0 || x.bad) { free(x.out); return NULL; }
    return x.out;
}

char *jr_raw(const char *v, const char *e)
{
    const char *ve = v ? skip_value(v, e) : NULL;
    if (!ve) return NULL;
    char *o = malloc((size_t)(ve - v) + 1);
    if (o) { memcpy(o, v, (size_t)(ve - v)); o[ve - v] = 0; }
    return o;
}

/* ---------- strict JSON (RFC 8259), for a file from outside ---------- */

#define JR_DEPTH 64

static const char *v_value(const char *p, const char *e, int depth);

static const char *v_string(const char *p, const char *e)   /* p at the opening quote */
{
    for (p++; p < e; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"') return p + 1;
        if (c < 0x20) return NULL;                 /* a control character must be escaped */
        if (c != '\\') continue;
        if (++p >= e) return NULL;
        if (*p == 'u') {
            for (int i = 1; i <= 4; i++)
                if (p + i >= e || !strchr("0123456789abcdefABCDEF", p[i]) || !p[i]) return NULL;
            p += 4;
        } else if (!strchr("\"\\/bfnrt", *p) || !*p) return NULL;
    }
    return NULL;
}

static const char *v_digits(const char *p, const char *e)   /* one or more */
{
    if (p >= e || *p < '0' || *p > '9') return NULL;
    while (p < e && *p >= '0' && *p <= '9') p++;
    return p;
}

static const char *v_number(const char *p, const char *e)
{
    if (p < e && *p == '-') p++;
    if (p < e && *p == '0') p++;                  /* no leading zeros */
    else if (!(p = v_digits(p, e))) return NULL;
    if (p < e && *p == '.' && !(p = v_digits(p + 1, e))) return NULL;
    if (p < e && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < e && (*p == '+' || *p == '-')) p++;
        if (!(p = v_digits(p, e))) return NULL;
    }
    return p;
}

static const char *v_word(const char *p, const char *e, const char *w)
{
    size_t n = strlen(w);
    return (size_t)(e - p) >= n && !memcmp(p, w, n) ? p + n : NULL;
}

/* members or elements, with no comma before the end */
static const char *v_list(const char *p, const char *e, int depth, char close)
{
    p = ws(p + 1, e);
    if (p < e && *p == close) return p + 1;
    for (;;) {
        if (close == '}') {
            if (p >= e || *p != '"' || !(p = v_string(p, e))) return NULL;
            p = ws(p, e);
            if (p >= e || *p != ':') return NULL;
            p++;
        }
        if (!(p = v_value(p, e, depth))) return NULL;
        p = ws(p, e);
        if (p < e && *p == close) return p + 1;
        if (p >= e || *p != ',') return NULL;
        p = ws(p + 1, e);
    }
}

static const char *v_value(const char *p, const char *e, int depth)
{
    p = ws(p, e);
    if (p >= e) return NULL;
    switch (*p) {
    case '{': case '[': return depth < JR_DEPTH ? v_list(p, e, depth + 1, *p == '{' ? '}' : ']') : NULL;
    case '"': return v_string(p, e);
    case 't': return v_word(p, e, "true");
    case 'f': return v_word(p, e, "false");
    case 'n': return v_word(p, e, "null");
    default: return v_number(p, e);
    }
}

int jr_whole(const char *b, const char *e)
{
    const char *p = ws(b, e);
    if (p >= e || (*p != '{' && *p != '[')) return 0;
    p = v_value(p, e, 0);
    return p && ws(p, e) == e;
}
