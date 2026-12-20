// SPDX-License-Identifier: AGPL-3.0-or-later
/* DMR callers' names (dmrid.c): answers kept and given, unknown IDs, names
 * asked for again after a day, a rest after a failure, the least recently
 * heard dropped when the cache is full, and the thread against a stand-in
 * service. Made-up callsigns only. Run by make check (test-dmrid). */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../dmrid.h"

static int checks, failed;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define HOUR (3600LL * 1000000)

static const char *ANSWER = "{\"id\":2340001,\"callsign\":\"XX0AAA\",\"name\":\"Alex\",\"country\":\"Testland\"}";

static void answers(void)
{
    static struct dmrid d;
    struct dmrid_entry e;
    char b[48];
    dmrid_start(&d, "https://ids.example/v1/dmr/id/", NULL, NULL, NULL);

    CHECK(dmrid_get(&d, 2340001, 1, &e) == DMRID_EMPTY, "not known at first");
    CHECK(d.nq == 1 && d.q[0] == 2340001, "asked for: %d queued", d.nq);
    CHECK(dmrid_get(&d, 2340001, 2, &e) == DMRID_EMPTY && d.nq == 1, "asked for once, not twice: %d", d.nq);
    d.nq = 0;

    dmrid_answer(&d, 2340001, 200, ANSWER, 10);
    CHECK(dmrid_get(&d, 2340001, 20, &e) == DMRID_KNOWN, "known once answered");
    CHECK(!strcmp(e.callsign, "XX0AAA") && !strcmp(e.name, "Alex") && !strcmp(e.country, "Testland"), "the answer: %s %s %s", e.callsign, e.name, e.country);
    dmrid_label(&e, b, sizeof b);
    CHECK(!strcmp(b, "XX0AAA Alex"), "the label: %s", b);
    CHECK(d.nq == 0, "a fresh name is not asked for again");

    /* a day on: still given, and asked for again */
    CHECK(dmrid_get(&d, 2340001, 10 + 24 * HOUR, &e) == DMRID_KNOWN && d.nq == 1, "a day old: given, and asked again (%d)", d.nq);
    d.nq = 0;

    /* unknown: kept for an hour */
    dmrid_answer(&d, 2349999, 404, "{\"error\":\"unknown id\"}", 100);
    CHECK(dmrid_get(&d, 2349999, 200, &e) == DMRID_UNKNOWN && d.nq == 0, "unknown, not asked again within the hour");
    CHECK(dmrid_get(&d, 2349999, 100 + HOUR, &e) == DMRID_UNKNOWN && d.nq == 1, "asked again after the hour");
    d.nq = 0;

    /* a callsign alone */
    dmrid_answer(&d, 2340002, 200, "{\"id\":2340002,\"callsign\":\"XX0BBB\",\"name\":\"\",\"country\":\"\"}", 100);
    dmrid_get(&d, 2340002, 200, &e);
    dmrid_label(&e, b, sizeof b);
    CHECK(!strcmp(b, "XX0BBB"), "a callsign alone: %s", b);

    /* a failure: nothing kept, nothing asked for a minute, and a name had kept */
    dmrid_answer(&d, 2340001, 500, "oops", 1000);
    CHECK(d.failed == 1, "a failure counted");
    CHECK(dmrid_get(&d, 2340003, 1000 + 1000000, &e) == DMRID_EMPTY && d.nq == 0, "resting after a failure");
    CHECK(dmrid_get(&d, 2340001, 2000, &e) == DMRID_KNOWN && !strcmp(e.callsign, "XX0AAA"), "a name kept through a failure");
    dmrid_get(&d, 2340003, 1000 + DMRID_BACKOFF_US, &e);
    CHECK(d.nq == 1, "asked again after the rest");
    d.nq = 0;
    dmrid_answer(&d, 2340004, 200, "{\"id\":2340004}", 5 * HOUR);   /* no callsign: makes no sense */
    CHECK(d.failed == 2 && dmrid_get(&d, 2340004, 5 * HOUR, &e) == DMRID_EMPTY, "an answer with no callsign is a failure");

    /* not an ID the service takes: never asked */
    d.quiet_until = 0;
    CHECK(dmrid_get(&d, 91, 10 * HOUR, &e) == DMRID_EMPTY && d.nq == 0, "a talkgroup-sized number not asked");
    CHECK(dmrid_get(&d, 0, 10 * HOUR, &e) == DMRID_EMPTY && d.nq == 0, "0 not asked");

    /* nowhere to ask */
    dmrid_set_base(&d, "");
    CHECK(d.n == 0, "a new address forgets the old one's answers");
    CHECK(dmrid_get(&d, 2340001, 10 * HOUR, &e) == DMRID_EMPTY && d.nq == 0, "no address: nothing asked");
}

static void full(void)
{
    static struct dmrid d;
    struct dmrid_entry e;
    char body[128];
    dmrid_start(&d, "https://ids.example/", NULL, NULL, NULL);
    for (int i = 0; i < DMRID_CACHE; i++) {
        snprintf(body, sizeof body, "{\"callsign\":\"XX%04d\"}", i);
        dmrid_answer(&d, 3000000 + (uint32_t)i, 200, body, 1000 + i);
    }
    CHECK(d.n == DMRID_CACHE, "full: %d", d.n);
    dmrid_get(&d, 3000000, 5000, &e);   /* the first, heard again */
    dmrid_answer(&d, 3999999, 200, "{\"callsign\":\"XX9999\"}", 6000);
    CHECK(d.n == DMRID_CACHE, "still full: %d", d.n);
    CHECK(dmrid_get(&d, 3999999, 7000, &e) == DMRID_KNOWN, "the newest kept");
    CHECK(dmrid_get(&d, 3000000, 7000, &e) == DMRID_KNOWN, "the one heard again kept");
    d.nq = 0;
    CHECK(dmrid_get(&d, 3000001, 7000, &e) == DMRID_EMPTY, "the least recently heard dropped");
}

/* the thread, against a stand-in service */
static char asked_url[260];
static int fetches;
static volatile int answered;

static int fake_fetch(const char *url, char *out, int on, char *why, int wn)
{
    (void)why; (void)wn;
    fetches++;
    snprintf(asked_url, sizeof asked_url, "%s", url);
    if (strstr(url, "/2340001")) { snprintf(out, (size_t)on, "%s", ANSWER); return 200; }
    snprintf(out, (size_t)on, "{\"error\":\"unknown id\"}");
    return 404;
}

static void on_done(void *arg, uint32_t id) { (void)arg; (void)id; __atomic_add_fetch(&answered, 1, __ATOMIC_SEQ_CST); }

static long long mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void thread(void)
{
    static struct dmrid d;
    struct dmrid_entry e;
    CHECK(dmrid_start(&d, "https://ids.example/v1/dmr/id/", fake_fetch, on_done, NULL) == 0, "started");
    CHECK(dmrid_get(&d, 2340001, mono(), &e) == DMRID_EMPTY, "not known yet");
    for (int i = 0; i < 200 && !answered; i++) usleep(10000);
    CHECK(answered == 1, "answered: %d", answered);
    CHECK(!strcmp(asked_url, "https://ids.example/v1/dmr/id/2340001"), "the address asked: %s", asked_url);
    CHECK(dmrid_get(&d, 2340001, mono(), &e) == DMRID_KNOWN && !strcmp(e.callsign, "XX0AAA"), "known after the answer");
    dmrid_get(&d, 2345678, mono(), &e);
    for (int i = 0; i < 200 && answered < 2; i++) usleep(10000);
    CHECK(dmrid_get(&d, 2345678, mono(), &e) == DMRID_UNKNOWN, "unknown after a 404");
    CHECK(fetches == 2, "one request each: %d", fetches);
    dmrid_stop(&d);
    CHECK(!d.running, "stopped");
}

int main(void)
{
    answers();
    full();
    thread();
    printf("dmrid: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
