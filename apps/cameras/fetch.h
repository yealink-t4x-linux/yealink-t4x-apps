// SPDX-License-Identifier: AGPL-3.0-or-later
/* fetch: gets one picture from an address, again and again. http:// and
 * https:// (the phone's build only) over a connection kept open between
 * pictures, with Basic or Digest login from user:password@ in the address;
 * file:// reads a file (the simulator's tests). One fetcher per camera, used
 * by one thread. */
#ifndef FETCH_H
#define FETCH_H

#include <stddef.h>

typedef struct fetcher fetcher;

fetcher *fetch_new(const char *url);
void fetch_free(fetcher *f);
/* The next picture: 0 with *body, *len (the fetcher's own buffer, good until
 * the next call), or -1 with a few words for the screen in err. */
int fetch_get(fetcher *f, unsigned char **body, size_t *len, char *err, size_t errn);
/* The same for an answer that is not a picture (a camera's API): 0 with *body NUL terminated, or -1. */
int fetch_text(fetcher *f, unsigned char **body, size_t *len, char *err, size_t errn);
/* Close the connection (it is opened again by the next fetch_get). */
void fetch_close(fetcher *f);
/* From another thread: wake a fetch_get waiting on the network, which then fails. */
void fetch_abort(fetcher *f);
/* The address without any password in it, for the log. */
const char *fetch_where(const fetcher *f);

/* For the other logins (rtsp.c): MD5 of a string as 32 hex digits, base64,
 * and one key's value from a WWW-Authenticate header. */
void login_md5_hex(const char *str, char out[33]);
void login_base64(const char *in, char *out, size_t outn);
void login_param(const char *h, const char *key, char *out, size_t outn);

#endif
