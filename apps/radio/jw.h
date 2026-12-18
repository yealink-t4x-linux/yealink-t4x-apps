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
void jw_members(struct jw *w, const char *members);   /* "k":v,... already written, into the object being written; NULL: none */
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
/* each member of the object at o: fn gets the key (not ended by a zero) and the value's
 * text; it returns non-zero to stop. 0 when all were seen, 1 stopped, -1 not an object */
int jr_each(const char *o, const char *e, int (*fn)(const char *key, size_t kn, const char *v, const char *ve, void *arg), void *arg);
/* the members of the object at o whose keys are not in known (ended by NULL), as the
 * text "k":v,... to give jw_members() when writing it back: malloc'd, or NULL for none */
char *jr_extra(const char *o, const char *e, const char *const known[]);
/* 1 if b to e is one object or array of strict JSON (RFC 8259), with nothing after it
 * but spaces: not cut short, no trailing comma, nested at most 64 deep */
int jr_whole(const char *b, const char *e);
/* the value at v as its text, malloc'd; NULL if there is none */
char *jr_raw(const char *v, const char *e);
#endif
