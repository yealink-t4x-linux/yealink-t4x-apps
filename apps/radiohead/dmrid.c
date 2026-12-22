// SPDX-License-Identifier: AGPL-3.0-or-later
/* dmrid: who a DMR ID is. See dmrid.h. */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "dmrid.h"
#include "jw.h"

static long long mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* the service takes 6 to 9 digits: a 9-digit hotspot ID is its first 7 */
static int askable(uint32_t id) { return id >= 100000 && id <= 999999999; }

static struct dmrid_entry *find(struct dmrid *d, uint32_t id)
{
    for (int i = 0; i < d->n; i++) if (d->e[i].id == id) return &d->e[i];
    return NULL;
}

/* a slot for id: its own, a free one, or the least recently asked for */
static struct dmrid_entry *slot(struct dmrid *d, uint32_t id)
{
    struct dmrid_entry *e = find(d, id);
    if (e) return e;
    if (d->n < DMRID_CACHE) return &d->e[d->n++];
    e = &d->e[0];
    for (int i = 1; i < d->n; i++) if (d->e[i].used < e->used) e = &d->e[i];
    return e;
}

static int queued(struct dmrid *d, uint32_t id)
{
    if (d->busy == id) return 1;
    for (int i = 0; i < d->nq; i++) if (d->q[i] == id) return 1;
    return 0;
}

/* ask for id, newest first: a full queue drops the oldest, whose call has likely ended */
static void enqueue(struct dmrid *d, uint32_t id)
{
    if (queued(d, id)) return;
    if (d->nq == DMRID_QUEUE) { memmove(d->q, d->q + 1, sizeof d->q[0] * (DMRID_QUEUE - 1)); d->nq--; }
    d->q[d->nq++] = id;
    pthread_cond_signal(&d->cond);
}

int dmrid_get(struct dmrid *d, uint32_t id, long long now, struct dmrid_entry *out)
{
    if (!askable(id)) return DMRID_EMPTY;
    pthread_mutex_lock(&d->lock);
    if (!d->base[0]) { pthread_mutex_unlock(&d->lock); return DMRID_EMPTY; }
    struct dmrid_entry *e = find(d, id);
    int st = DMRID_EMPTY;
    if (e) {
        e->used = now;
        st = e->state;
        if (out) *out = *e;
    }
    long long ttl = st == DMRID_KNOWN ? DMRID_FOUND_US : DMRID_UNKNOWN_US;
    if ((!e || now - e->at >= ttl) && now >= d->quiet_until) enqueue(d, id);
    pthread_mutex_unlock(&d->lock);
    return st;
}

void dmrid_answer(struct dmrid *d, uint32_t id, int status, const char *body, long long now)
{
    struct dmrid_entry got;
    memset(&got, 0, sizeof got);
    got.id = id;
    got.at = got.used = now;
    if (status == 200 && body) {
        const char *end = body + strlen(body);
        if (jr_str(body, end, "callsign", got.callsign, sizeof got.callsign) && got.callsign[0]) {
            jr_str(body, end, "name", got.name, sizeof got.name);
            jr_str(body, end, "country", got.country, sizeof got.country);
            got.state = DMRID_KNOWN;
        }
    } else if (status == 404) {
        got.state = DMRID_UNKNOWN;
    }
    pthread_mutex_lock(&d->lock);
    if (got.state == DMRID_EMPTY) {
        /* no answer, or one that made no sense: rest, and keep what we had */
        d->failed++;
        d->quiet_until = now + DMRID_BACKOFF_US;
    } else {
        struct dmrid_entry *e = slot(d, id);
        long long used = e->id == id ? e->used : now;
        *e = got;
        if (used > e->used) e->used = used;
    }
    pthread_mutex_unlock(&d->lock);
}

void dmrid_label(const struct dmrid_entry *e, char *buf, int n)
{
    if (e->name[0]) snprintf(buf, (size_t)n, "%s %s", e->callsign, e->name);
    else snprintf(buf, (size_t)n, "%s", e->callsign);
}

static void *work(void *arg)
{
    struct dmrid *d = arg;
    static char body[1024];   /* the one thread's */
    pthread_mutex_lock(&d->lock);
    for (;;) {
        while (!d->stop && !d->nq) pthread_cond_wait(&d->cond, &d->lock);
        if (d->stop) break;
        uint32_t id = d->q[--d->nq];   /* the newest: the call most likely still going */
        if (mono_us() < d->quiet_until) continue;
        if (!d->base[0]) continue;
        char url[260], why[96] = "";
        snprintf(url, sizeof url, "%s%u", d->base, id);
        d->busy = id;
        d->asked++;
        pthread_mutex_unlock(&d->lock);
        int st = d->fetch(url, body, sizeof body, why, sizeof why);
        dmrid_answer(d, id, st, st >= 0 ? body : NULL, mono_us());
        pthread_mutex_lock(&d->lock);
        d->busy = 0;
        pthread_mutex_unlock(&d->lock);
        if (d->done) d->done(d->arg, id);
        pthread_mutex_lock(&d->lock);
    }
    pthread_mutex_unlock(&d->lock);
    return NULL;
}

int dmrid_start(struct dmrid *d, const char *base, dmrid_fetch_fn fetch, void (*done)(void *, uint32_t), void *arg)
{
    memset(d, 0, sizeof *d);
    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->cond, NULL);
    snprintf(d->base, sizeof d->base, "%s", base);
    d->fetch = fetch;
    d->done = done;
    d->arg = arg;
    if (!fetch) return 0;   /* the tests: answers by hand */
    if (pthread_create(&d->thread, NULL, work, d) != 0) return -1;
    d->running = 1;
    return 0;
}

void dmrid_set_base(struct dmrid *d, const char *base)
{
    pthread_mutex_lock(&d->lock);
    if (strcmp(d->base, base)) {
        snprintf(d->base, sizeof d->base, "%s", base);
        d->n = d->nq = 0;   /* another service's answers are not this one's */
        d->quiet_until = 0;
    }
    pthread_mutex_unlock(&d->lock);
}

void dmrid_stop(struct dmrid *d)
{
    if (!d->running) return;
    pthread_mutex_lock(&d->lock);
    d->stop = 1;
    pthread_cond_signal(&d->cond);
    pthread_mutex_unlock(&d->lock);
    pthread_join(d->thread, NULL);
    d->running = 0;
}
