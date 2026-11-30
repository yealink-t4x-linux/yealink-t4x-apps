// SPDX-License-Identifier: AGPL-3.0-or-later
/* jw: write JSON into a buffer, and read it back with libt48's reader. Commas
 * are put in by themselves. If the buffer fills, err is set and the text is
 * cut; the caller sends nothing. */
#ifndef RADIO_JW_H
#define RADIO_JW_H
#include <stddef.h>

struct jw {
    char *b;
    size_t cap, n;
    int depth, err;
    unsigned char first[16];   /* nothing written yet at this depth */
    int after_key;
};

void jw_init(struct jw *w, char *buf, size_t cap);
void jw_obj(struct jw *w);
void jw_obj_end(struct jw *w);
void jw_arr(struct jw *w);
void jw_arr_end(struct jw *w);
void jw_key(struct jw *w, const char *k);
void jw_str(struct jw *w, const char *s);
void jw_int(struct jw *w, long long v);
void jw_bool(struct jw *w, int v);
void jw_null(struct jw *w);
void jw_raw(struct jw *w, const char *json);   /* a value already written */
/* key and value together */
void jw_kstr(struct jw *w, const char *k, const char *s);
void jw_kint(struct jw *w, const char *k, long long v);
void jw_kbool(struct jw *w, const char *k, int v);
/* end with a newline: one message, ready to send. The text's length, or -1 if it did not fit. */
int jw_line(struct jw *w);

/* reading: a member of the object at o (text ending at e) */
int jr_str(const char *o, const char *e, const char *key, char *out, size_t n);   /* 1 if found */
int jr_int(const char *o, const char *e, const char *key, long long *v);
long long jr_int_or(const char *o, const char *e, const char *key, long long def);
int jr_bool_or(const char *o, const char *e, const char *key, int def);
int jr_is_null(const char *v, const char *e);
#endif
