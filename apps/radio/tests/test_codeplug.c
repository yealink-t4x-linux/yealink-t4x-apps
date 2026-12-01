// SPDX-License-Identifier: AGPL-3.0-or-later
/* The code plug on its own (codeplug.c): format version 2 read and written back
 * with everything this app does not use kept, version 1 read and written as
 * version 2, a DMR section from a newer app kept whole, and the numbers and ids
 * of channels it does not use still taken. Run by make check (test-codeplug). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../codeplug.h"

static int checks, failed;
static char dir[256];

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void put(const char *name, const char *text)
{
    char p[400];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "w");
    fputs(text, f);
    fclose(f);
}

static char *get(const char *name)
{
    static char b[64 * 1024];
    char p[400];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "r");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n] = 0;
    return b;
}

static char *path(const char *name)
{
    static char p[400];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    return p;
}

static const char V2[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 2,\n"
    "  \"meta\": { \"by\": \"a website\" },\n"
    "  \"station\": { \"callsign\": \"M0ABC\", \"locator\": \"IO91\" },\n"
    "  \"settings\": { \"tx_timeout\": 120, \"channel\": \"alice-pc\", \"zone\": \"home\" },\n"
    "  \"devices\": [ { \"id\": \"dmr-net\", \"name\": \"DMR network\", \"module\": \"mmdvm-net\", \"server\": \"bm\" },\n"
    "               { \"id\": \"modem\", \"name\": \"Hotspot\", \"module\": \"mmdvm\",\n"
    "                 \"connection\": { \"type\": \"udp\", \"host\": \"192.0.2.10\", \"port\": 3334 } } ],\n"
    "  \"servers\": [ { \"id\": \"bm\", \"name\": \"BrandMeister\", \"module\": \"mmdvm-net\", \"host\": \"bm.example\",\n"
    "                 \"port\": 62031, \"password\": \"pw\", \"options\": \"TS2=2350;\", \"region\": \"uk\" } ],\n"
    "  \"modes\": {\n"
    "    \"fm\": { \"version\": 1, \"channels\": [ { \"id\": \"gb3xx\", \"number\": 1, \"name\": \"GB3XX\",\n"
    "             \"rf\": { \"frequency\": 145687500, \"tx_offset\": -600000 }, \"tx_tone\": \"118.8\" } ] },\n"
    "    \"dmr\": { \"version\": 1, \"radio_id\": 2345678,\n"
    "      \"contacts\": [ { \"id\": \"tg-uk\", \"name\": \"UK Wide\", \"call\": \"group\", \"number\": 2350, \"note\": \"busy\" },\n"
    "                    { \"id\": \"alice\", \"name\": \"Alice Z\\u00fcrich\", \"call\": \"private\", \"number\": 2345001 },\n"
    "                    { \"id\": \"zurich\", \"name\": \"Z\xc3\xbcrich\", \"call\": \"group\", \"number\": 2280 },\n"
    "                    { \"id\": \"tg-uk\", \"name\": \"Again\", \"call\": \"group\", \"number\": 1 } ],\n"
    "      \"rx_groups\": [ { \"id\": \"uk\", \"name\": \"UK\", \"contacts\": [\"tg-uk\"] } ],\n"
    "      \"channels\": [\n"
    "        { \"id\": \"uk-wide\", \"number\": 3, \"name\": \"UK Wide\", \"server\": \"bm\", \"slot\": 2, \"contact\": \"tg-uk\", \"rx_group\": \"uk\" },\n"
    "        { \"id\": \"hotspot\", \"number\": 2, \"name\": \"Hotspot\", \"device\": \"modem\", \"rf\": { \"frequency\": 438800000 },\n"
    "          \"colour_code\": 1, \"slot\": 2, \"contact\": \"tg-uk\" },\n"
    "        { \"id\": \"alice-pc\", \"number\": 4, \"name\": \"Alice\", \"server\": \"bm\", \"slot\": 1, \"contact\": \"alice\" },\n"
    "        { \"id\": \"again\", \"number\": 3, \"name\": \"Number 3 again\", \"slot\": 1, \"contact\": \"tg-uk\" },\n"
    "        { \"id\": \"nobody\", \"number\": 5, \"name\": \"No such contact\", \"slot\": 1, \"contact\": \"ghost\" } ] },\n"
    "    \"m17\": { \"version\": 1, \"channels\": [ { \"id\": \"m17-c\", \"number\": 7, \"name\": \"M17 C\" } ] }\n"
    "  },\n"
    "  \"zones\": [ { \"id\": \"home\", \"name\": \"Home\", \"channels\": [\"gb3xx\", \"uk-wide\", \"m17-c\"] } ]\n"
    "}\n";

static const char V1[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 1,\n"
    "  \"station\": { \"callsign\": \"M0TST\", \"dmr_id\": 2340001 },\n"
    "  \"settings\": { \"tx_timeout\": 180, \"tx_audio\": \"tone\", \"memory\": 3 },\n"
    "  \"devices\": [ { \"id\": \"dmr-net\", \"name\": \"DMR network\", \"module\": \"mmdvm-net\", \"server\": \"test\" } ],\n"
    "  \"servers\": [ { \"id\": \"test\", \"name\": \"Test\", \"module\": \"mmdvm-net\", \"host\": \"127.0.0.1\", \"port\": 62031,\n"
    "                 \"password\": \"pw\", \"values\": { \"options\": \"X=1;\" } } ],\n"
    "  \"contacts\": [ { \"id\": \"tg-uk\", \"name\": \"UK Wide\", \"dmr\": { \"kind\": \"group\", \"dmr_id\": 2350 } } ],\n"
    "  \"memories\": [ { \"id\": \"m3\", \"number\": 3, \"name\": \"UK\", \"mode\": \"dmr\",\n"
    "                  \"values\": { \"server\": \"test\", \"contact\": \"tg-uk\", \"slot\": 2 } },\n"
    "                { \"id\": \"m4\", \"number\": 4, \"name\": \"TG 91\", \"mode\": \"dmr\",\n"
    "                  \"values\": { \"contact\": { \"kind\": \"group\", \"dmr_id\": 91 }, \"slot\": 1 } } ]\n"
    "}\n";

static void test_v2(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("v2.json", V2);
    CHECK(cp_load(cp, path("v2.json"), err, sizeof err) == 0, "version 2 loads: %s", err);
    CHECK(!strcmp(cp->callsign, "M0ABC") && cp->dmr_id == 2345678 && cp->tx_timeout == 120, "station and settings");
    /* used: uk-wide and alice-pc; the radio channel, the number twice and the missing contact are kept, not used */
    CHECK(cp->nmemories == 2, "two channels this app can use, not %d", cp->nmemories);
    CHECK(cp_memory_number(cp, 3) && !strcmp(cp_memory_number(cp, 3)->id, "uk-wide"), "channel 3 is the first one with it");
    CHECK(cp->memory == 4, "settings.channel by id: channel 4, not %d", cp->memory);
    const struct cp_memory *a = cp_memory_number(cp, 4);
    CHECK(a && a->kind == CP_PRIVATE && a->dmr_id == 2345001 && !strcmp(a->contact, "alice"), "a private call through its contact");
    CHECK(!strcmp(cp->note, "Channel 3 is in the code plug twice"), "the note: %s", cp->note);
    CHECK(cp->ncontacts == 3, "three contacts, the one with an id twice kept aside: %d", cp->ncontacts);
    for (int n = 1; n <= 7; n++) CHECK(cp_number_taken(cp, n) == (n != 6), "number %d taken: %d", n, cp_number_taken(cp, n));
    char id[32];
    cp_new_channel_id(cp, 9, id, sizeof id);
    CHECK(!strcmp(id, "ch-9"), "a new id: %s", id);
    /* a change on the phone, a talkgroup no contact has, then saved */
    snprintf(cp->memories[0].name, sizeof cp->memories[0].name, "UK Wide 2");
    cp->memories[1].kind = CP_GROUP;
    cp->memories[1].dmr_id = 4000;
    CHECK(cp_save(cp, path("v2.json")) == 0, "saved");
    const char *out = get("v2.json");
    const char *kept[] = {"\"meta\":{ \"by\": \"a website\" }", "\"locator\":\"IO91\"", "\"zone\":\"home\"", "\"host\":\"192.0.2.10\"",
                          "\"port\":3334", "\"region\":\"uk\"", "\"fm\":{ \"version\": 1", "\"tx_tone\": \"118.8\"", "\"m17\":",
                          "\"rx_groups\":[", "\"rx_group\":\"uk\"", "\"note\":\"busy\"", "\"colour_code\": 1",
                          "\"id\": \"again\"", "\"contact\": \"ghost\"", "\"name\": \"Again\"",
                          "\"zones\":[ { \"id\": \"home\"", "Z\xc3\xbcrich", "\"name\":\"UK Wide 2\"", "\"channel\":\"alice-pc\"",
                          "\"version\":2", "\"contact\":\"tg-4000\"", "\"id\":\"tg-4000\",\"name\":\"TG 4000\"", NULL};
    for (const char **k = kept; *k; k++) CHECK(strstr(out, *k) != NULL, "kept on save: %s", *k);
    CHECK(strstr(out, "\\u00c3") == NULL, "UTF-8 is not escaped byte by byte");
    /* and it reads back the same */
    struct codeplug *again = calloc(1, sizeof *again);
    CHECK(cp_load(again, path("v2.json"), err, sizeof err) == 0, "the saved file loads: %s", err);
    CHECK(again->nmemories == 2 && again->ncontacts == 4 && again->ntaken == cp->ntaken, "the same again: %d %d %d",
          again->nmemories, again->ncontacts, again->ntaken);
    cp_free(again);
    free(again);
    cp_free(cp);
    free(cp);
}

static void test_v1(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("v1.json", V1);
    CHECK(cp_load(cp, path("v1.json"), err, sizeof err) == 0, "version 1 loads: %s", err);
    CHECK(cp->nmemories == 2 && cp->memory == 3 && cp->dmr_id == 2340001 && !strcmp(cp->tx_audio, "tone"), "version 1's values");
    CHECK(!strcmp(cp->servers[0].options, "X=1;"), "a server's options from its values");
    CHECK(cp_save(cp, path("v1.json")) == 0, "saved");
    const char *out = get("v1.json");
    const char *want[] = {"\"version\":2", "\"modes\":{\"dmr\":{\"version\":1,\"radio_id\":2340001", "\"channel\":\"m3\"",
                          "\"options\":\"X=1;\"", "\"contact\":\"tg-uk\"", "\"contact\":\"tg-91\"", NULL};
    for (const char **k = want; *k; k++) CHECK(strstr(out, *k) != NULL, "version 2 written: %s", *k);
    CHECK(strstr(out, "\"memories\"") == NULL && strstr(out, "\"values\"") == NULL, "nothing of version 1 left");
    cp_free(cp);
    free(cp);
}

static void test_refusals(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    cp_default(cp);
    put("newer.json", "{ \"format\": \"radio-codeplug\", \"version\": 3 }");
    CHECK(cp_load(cp, path("newer.json"), err, sizeof err) < 0 && !strcmp(err, "code plug is from a newer version"), "a newer file: %s", err);
    CHECK(cp->nmemories == 4, "and the one in use is as it was");
    put("cut.json", "{ \"format\": \"radio-codeplug\", \"version\": 1, \"memories\": [ cut short");
    CHECK(cp_load(cp, path("cut.json"), err, sizeof err) < 0 && !strcmp(err, "code plug is not whole JSON"), "cut short: %s", err);
    put("trail.json", "{ \"format\": \"radio-codeplug\", \"version\": 2 } and more");
    CHECK(cp_load(cp, path("trail.json"), err, sizeof err) < 0 && !strcmp(err, "code plug is not whole JSON"), "with more after it: %s", err);
    put("str.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"station\": { \"callsign\": \"M0 }");
    CHECK(cp_load(cp, path("str.json"), err, sizeof err) < 0, "a string not ended");
    put("other.json", "{ \"format\": \"something else\", \"version\": 1 }");
    CHECK(cp_load(cp, path("other.json"), err, sizeof err) < 0 && !strcmp(err, "not a code plug"), "not a code plug: %s", err);
    /* a DMR section from a newer app: kept whole, none of it used */
    put("dmr9.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"dmr\": { \"version\": 9,"
                     " \"channels\": [ { \"id\": \"x\", \"number\": 8, \"new\": true } ] } } }");
    CHECK(cp_load(cp, path("dmr9.json"), err, sizeof err) == 0, "a newer DMR section loads: %s", err);
    CHECK(cp->nmemories == 0 && cp_number_taken(cp, 8) && !strcmp(cp->note, "DMR is from a newer Radio: not shown"), "and is not used");
    CHECK(cp_save(cp, path("dmr9.json")) == 0 && strstr(get("dmr9.json"), "\"version\": 9") && strstr(get("dmr9.json"), "\"new\": true"),
          "and is written back whole");
    cp_free(cp);
    free(cp);
}

int main(void)
{
    snprintf(dir, sizeof dir, "/tmp/test_codeplug.XXXXXX");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    test_v2();
    test_v1();
    test_refusals();
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) { /* a temporary folder left behind */ }
    printf("test_codeplug: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
