// SPDX-License-Identifier: AGPL-3.0-or-later
/* dmrid: who a DMR ID is, looked up over the network one ID at a time and kept
 * in memory, never on flash.
 *
 * A caller not in the code plug's contacts is shown by number at once; the
 * lookup runs on a thread of its own, one request at a time, and done() says
 * when an answer is in, so the call can be shown again with the name. Audio
 * never waits for it.
 *
 * The service answers GET <base><id> with {"id", "callsign", "name",
 * "country"}, or 404 for an ID it doesn't know (dv-lists, from RadioID).
 * A name is kept for a day and an unknown ID for an hour; the least recently
 * heard is dropped when the cache is full. After a failed request nothing
 * more is asked for a minute. */
#ifndef DMRID_H
#define DMRID_H

#include <pthread.h>
#include <stdint.h>

#define DMRID_CACHE 1024
#define DMRID_QUEUE 8
#define DMRID_FOUND_US   (24LL * 3600 * 1000000)   /* a name, before it is asked again */
#define DMRID_UNKNOWN_US (3600LL * 1000000)        /* an unknown ID */
#define DMRID_BACKOFF_US (60LL * 1000000)          /* after a failure */
#define DMRID_URL "https://dv-lists.big-cdn.com/v1/dmr/id/"

enum { DMRID_EMPTY, DMRID_KNOWN, DMRID_UNKNOWN };

struct dmrid_entry {
    uint32_t id;
    int state;                    /* DMRID_KNOWN or DMRID_UNKNOWN */
    char callsign[12], name[32], country[32];
    long long at;                 /* when it was answered */
    long long used;               /* when it was last asked for */
};

/* GET url: the HTTP status and the body, or -1 with why */
typedef int (*dmrid_fetch_fn)(const char *url, char *out, int on, char *why, int wn);

struct dmrid {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t thread;
    int running, stop;
    char base[240];               /* "": no lookups */
    dmrid_fetch_fn fetch;
    void (*done)(void *arg, uint32_t id);   /* on the lookup's thread */
    void *arg;
    struct dmrid_entry e[DMRID_CACHE];
    int n;
    uint32_t q[DMRID_QUEUE];
    int nq;
    uint32_t busy;                /* the ID being asked about, or 0 */
    long long quiet_until;        /* after a failure */
    int asked, failed;            /* requests made, and those that failed */
};

/* Start the lookup's thread. base: the service's address, the ID appended. 0, or -1 */
int dmrid_start(struct dmrid *d, const char *base, dmrid_fetch_fn fetch, void (*done)(void *, uint32_t), void *arg);
void dmrid_stop(struct dmrid *d);
/* the service's address, from a code plug read again; "": none, nothing asked for */
void dmrid_set_base(struct dmrid *d, const char *base);

/* Who id is. DMRID_KNOWN with *out filled, DMRID_UNKNOWN when the service
 * doesn't know it, or DMRID_EMPTY: not known yet, and asked for unless it
 * was already, or the service is resting after a failure. A name past its
 * day is still given while it is asked for again. */
int dmrid_get(struct dmrid *d, uint32_t id, long long now, struct dmrid_entry *out);

/* the service's answer to id: what the thread does with it (and the tests) */
void dmrid_answer(struct dmrid *d, uint32_t id, int status, const char *body, long long now);

/* "M0ABC Alan", or the callsign alone */
void dmrid_label(const struct dmrid_entry *e, char *buf, int n);

#endif
