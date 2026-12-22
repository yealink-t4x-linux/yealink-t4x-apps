// SPDX-License-Identifier: AGPL-3.0-or-later
/* The code plug on its own (codeplug.c): format version 2 read and written back
 * with everything this app does not use kept, version 1 read and written as
 * version 2, a DMR or M17 section from a newer app kept whole, M17's contacts
 * and channels, and the numbers and ids of channels it does not use still
 * taken. Run by make check (test-codeplug). */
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
    CHECK(cp->nmemories == 6, "and the one in use is as it was");
    put("cut.json", "{ \"format\": \"radio-codeplug\", \"version\": 1, \"memories\": [ cut short");
    CHECK(cp_load(cp, path("cut.json"), err, sizeof err) < 0 && !strcmp(err, "code plug is not valid JSON"), "cut short: %s", err);
    put("trail.json", "{ \"format\": \"radio-codeplug\", \"version\": 2 } and more");
    CHECK(cp_load(cp, path("trail.json"), err, sizeof err) < 0 && !strcmp(err, "code plug is not valid JSON"), "with more after it: %s", err);
    put("str.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"station\": { \"callsign\": \"M0 }");
    CHECK(cp_load(cp, path("str.json"), err, sizeof err) < 0, "a string not ended");
    /* strict JSON: what a lenient reader would take is refused, not copied into the app's own save */
    static const char *const loose[] = {
        "{ \"format\": \"radio-codeplug\", \"version\": 2, }",                          /* a trailing comma */
        "{ \"format\": \"radio-codeplug\", \"version\": 2, \"devices\": [ {}, ] }",   /* in an array */
        "{ \"format\": \"radio-codeplug\", \"version\": 2 \"x\": 1 }",                /* a comma missing */
        "{ \"format\": \"radio-codeplug\", \"version\": 02 }",                          /* a leading zero */
        "{ \"format\": \"radio-codeplug\", \"version\": 2, \"x\": 'y' }",             /* single quotes */
        "{ \"format\": \"radio-codeplug\", \"version\": 2, \"x\": tru }",
        "{ \"format\": \"radio-codeplug\", \"version\": 2, x: 1 }",                     /* a bare key */
        "{ \"format\": \"radio-codeplug\", \"version\": 2, \"x\": \"\\q\" }",     /* an escape JSON has not got */
        "{ \"format\": \"radio-codeplug\", \"version\": 2, \"x\": \"a\tb\" }",     /* a raw tab in a string */
        "{ \"format\": \"radio-codeplug\", \"version\": 2, \"x\": [ 1 } ]",           /* brackets crossed */
        NULL };
    for (int i = 0; loose[i]; i++) {
        put("loose.json", loose[i]);
        CHECK(cp_load(cp, path("loose.json"), err, sizeof err) < 0 && !strcmp(err, "code plug is not valid JSON"), "loose %d: %s", i, err);
    }
    {
        char deep[200];
        int n = 0;
        n += snprintf(deep + n, sizeof deep - (size_t)n, "{ \"format\": \"radio-codeplug\", \"version\": 2, \"x\": ");
        for (int i = 0; i < 70; i++) deep[n++] = '[';
        for (int i = 0; i < 70; i++) deep[n++] = ']';
        deep[n++] = '}'; deep[n] = 0;
        put("deep.json", deep);
        CHECK(cp_load(cp, path("deep.json"), err, sizeof err) < 0, "nested past 64 deep");
    }
    put("strict.json", "{\"format\":\"radio-codeplug\",\"version\":2,\"x\":[-0.5e+3,1E2,true,false,null,\"\\u00e9\\n\\\"\\/\"],\"y\":{}}");
    CHECK(cp_load(cp, path("strict.json"), err, sizeof err) == 0, "strict JSON of every kind loads: %s", err);
    cp_free(cp);
    cp_default(cp);
    put("other.json", "{ \"format\": \"something else\", \"version\": 1 }");
    CHECK(cp_load(cp, path("other.json"), err, sizeof err) < 0 && !strcmp(err, "not a code plug"), "not a code plug: %s", err);
    /* a DMR section from a newer app: kept whole, none of it used */
    put("dmr9.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"dmr\": { \"version\": 9,"
                     " \"channels\": [ { \"id\": \"x\", \"number\": 8, \"new\": true } ] } } }");
    CHECK(cp_load(cp, path("dmr9.json"), err, sizeof err) == 0, "a newer DMR section loads: %s", err);
    CHECK(cp->nmemories == 0 && cp_number_taken(cp, 8) && !strcmp(cp->note, "DMR is from a newer RadioHead: not shown"), "and is not used");
    CHECK(cp_save(cp, path("dmr9.json")) == 0 && strstr(get("dmr9.json"), "\"version\": 9") && strstr(get("dmr9.json"), "\"new\": true"),
          "and is written back whole");
    cp_free(cp);
    free(cp);
}

static const char M17[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 2,\n"
    "  \"station\": { \"callsign\": \"N0CALL\" },\n"
    "  \"settings\": { \"channel\": \"ref-c\" },\n"
    "  \"servers\": [ { \"id\": \"ref\", \"name\": \"Reflector\", \"module\": \"m17-net\", \"host\": \"m17.example.org\",\n"
    "                 \"designator\": \"M17-XYZ\", \"dashboard\": \"https://example.org\" } ],\n"
    "  \"modes\": {\n"
    "    \"dmr\": { \"version\": 1, \"radio_id\": 1234567, \"contacts\": [ { \"id\": \"tg-9\", \"call\": \"group\", \"number\": 9 } ],\n"
    "             \"channels\": [ { \"id\": \"tg9\", \"number\": 1, \"slot\": 2, \"contact\": \"tg-9\" } ] },\n"
    "    \"m17\": { \"version\": 1, \"note\": \"kept\",\n"
    "      \"contacts\": [ { \"id\": \"all\", \"name\": \"All\", \"callsign\": \"ALL\" },\n"
    "                    { \"id\": \"bob\", \"name\": \"Bob\", \"callsign\": \"N0BOB\", \"colour\": \"blue\" },\n"
    "                    { \"id\": \"nocall\", \"name\": \"No callsign\" } ],\n"
    "      \"channels\": [\n"
    "        { \"id\": \"ref-c\", \"number\": 7, \"name\": \"XYZ C\", \"server\": \"ref\", \"reflector_module\": \"C\", \"can\": 3,\n"
    "          \"contact\": \"all\", \"favourite\": true },\n"
    "        { \"id\": \"bob-d\", \"number\": 8, \"name\": \"Bob\", \"server\": \"ref\", \"reflector_module\": \"D\", \"contact\": \"bob\" },\n"
    "        { \"id\": \"two\", \"number\": 9, \"name\": \"Two letters\", \"reflector_module\": \"AB\", \"contact\": \"all\" },\n"
    "        { \"id\": \"none\", \"number\": 10, \"name\": \"No module\", \"contact\": \"all\" },\n"
    "        { \"id\": \"can99\", \"number\": 11, \"name\": \"CAN 99\", \"reflector_module\": \"A\", \"can\": 99, \"contact\": \"all\" },\n"
    "        { \"id\": \"ghost\", \"number\": 12, \"name\": \"No contact\", \"reflector_module\": \"A\", \"contact\": \"ghost\" },\n"
    "        { \"id\": \"dup\", \"number\": 1, \"name\": \"DMR's number\", \"reflector_module\": \"A\", \"contact\": \"all\" } ] }\n"
    "  }\n"
    "}\n";

static void test_m17(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("m17.json", M17);
    CHECK(cp_load(cp, path("m17.json"), err, sizeof err) == 0, "an M17 section loads: %s", err);
    CHECK(cp->nmemories == 3, "one DMR channel and two M17 channels used, not %d", cp->nmemories);
    CHECK(cp->nm17_contacts == 2, "two M17 contacts, the one with no callsign kept aside: %d", cp->nm17_contacts);
    const struct cp_memory *c = cp_memory_number(cp, 7), *b = cp_memory_number(cp, 8);
    CHECK(c && !strcmp(c->mode, "m17") && c->module == 'C' && c->can == 3 && !strcmp(c->callsign, "ALL") && !strcmp(c->server, "ref"),
          "channel 7: module C, CAN 3, to ALL");
    CHECK(b && b->module == 'D' && b->can == 0 && !strcmp(b->callsign, "N0BOB"), "channel 8: to N0BOB, CAN missing is 0");
    CHECK(cp->memory == 7, "settings.channel names an M17 channel: %d", cp->memory);
    CHECK(!strcmp(cp->servers[0].designator, "M17-XYZ") && cp->servers[0].port == 17000, "an M17 server: designator, port 17000 by default");
    CHECK(cp_m17_contact_find(cp, "n0bob") && !strcmp(cp_m17_contact_find(cp, "n0bob")->id, "bob"), "a contact by callsign, any case");
    CHECK(!strcmp(cp->note, "Channel 1 is in the code plug twice"), "the note: %s", cp->note);
    for (int n = 9; n <= 12; n++) CHECK(cp_number_taken(cp, n), "the channel not used still takes number %d", n);
    /* a destination with no contact, then saved: it is given one */
    struct cp_memory *m = cp_memory_number(cp, 8);
    snprintf(m->callsign, sizeof m->callsign, "N0XYZ");
    CHECK(cp_save(cp, path("m17.json")) == 0, "saved");
    const char *out = get("m17.json");
    const char *kept[] = {"\"note\":\"kept\"", "\"colour\":\"blue\"", "\"favourite\":true", "\"dashboard\":\"https://example.org\"",
                          "\"designator\":\"M17-XYZ\"", "\"id\": \"nocall\"", "\"reflector_module\": \"AB\"", "\"can\": 99",
                          "\"contact\": \"ghost\"", "\"id\": \"dup\"", "\"reflector_module\":\"C\",\"can\":3,\"contact\":\"all\"",
                          "\"id\":\"m17-n0xyz\",\"name\":\"N0XYZ\",\"callsign\":\"N0XYZ\"", "\"contact\":\"m17-n0xyz\"",
                          "\"channel\":\"ref-c\"", NULL};
    for (const char **k = kept; *k; k++) CHECK(strstr(out, *k) != NULL, "kept on save: %s", *k);
    CHECK(strstr(out, "\"password\"") == NULL, "no empty password written for an M17 server");
    struct codeplug *again = calloc(1, sizeof *again);
    CHECK(cp_load(again, path("m17.json"), err, sizeof err) == 0, "the saved file loads: %s", err);
    CHECK(again->nmemories == 3 && again->nm17_contacts == 3 && again->ntaken == cp->ntaken, "the same again: %d %d %d",
          again->nmemories, again->nm17_contacts, again->ntaken);
    CHECK(cp_memory_number(again, 8) && !strcmp(cp_memory_number(again, 8)->callsign, "N0XYZ"), "and channel 8 goes to N0XYZ");
    cp_free(again);
    free(again);

    /* a '#' destination, as #PARROT on a reflector, is used; a callsign M17 cannot carry refuses the code plug */
    put("m17hash.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"m17\": { \"version\": 1,"
                        " \"contacts\": [ { \"id\": \"parrot\", \"callsign\": \"#PARROT\" } ],"
                        " \"channels\": [ { \"id\": \"p\", \"number\": 10, \"reflector_module\": \"B\", \"contact\": \"parrot\" } ] } } }");
    CHECK(cp_load(cp, path("m17hash.json"), err, sizeof err) == 0, "a '#' contact loads: %s", err);
    CHECK(cp_memory_number(cp, 10) && !strcmp(cp_memory_number(cp, 10)->callsign, "#PARROT"), "and channel 10 goes to #PARROT");
    static const char *const unsendable[] = {"N0CALL!", "ABCDEFGHIJ", "A#B", "#", "#ABCDEFGHI", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", NULL};
    for (int i = 0; unsendable[i]; i++) {
        char text[400];
        snprintf(text, sizeof text, "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"m17\": { \"version\": 1,"
                                    " \"contacts\": [ { \"id\": \"x\", \"callsign\": \"%s\" } ] } } }", unsendable[i]);
        put("m17bad.json", text);
        CHECK(cp_load(cp, path("m17bad.json"), err, sizeof err) < 0 && !strncmp(err, "bad M17 callsign ", 17), "%s refused: %s", unsendable[i], err);
        CHECK(cp_memory_number(cp, 10) != NULL, "and the one in use is as it was");
    }

    /* an M17 section from a newer app: kept whole, none of it used, its numbers taken */
    put("m17v9.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"m17\": { \"version\": 9,"
                      " \"channels\": [ { \"id\": \"x\", \"number\": 8, \"new\": true } ] } } }");
    CHECK(cp_load(cp, path("m17v9.json"), err, sizeof err) == 0, "a newer M17 section loads: %s", err);
    CHECK(cp->nmemories == 0 && cp_number_taken(cp, 8) && !strcmp(cp->note, "M17 is from a newer RadioHead: not shown"), "and is not used");
    CHECK(cp_save(cp, path("m17v9.json")) == 0 && strstr(get("m17v9.json"), "\"version\": 9") && strstr(get("m17v9.json"), "\"new\": true"),
          "and is written back whole");

    /* the default: the test reflector, two M17 channels */
    cp_free(cp);
    cp_default(cp);
    CHECK(cp->nmemories == 6 && cp_memory_number(cp, 6) && cp_memory_number(cp, 6)->module == 'Z', "the default has the M17 parrot");
    CHECK(cp_save(cp, path("default.json")) == 0 && strstr(get("default.json"), "\"m17\":{\"version\":1") &&
          strstr(get("default.json"), "\"module\":\"m17-net\",\"host\":\"127.0.0.1\",\"port\":17000"), "and writes them");
    cp_free(cp);
    free(cp);
}

static const char EL[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 2,\n"
    "  \"station\": { \"callsign\": \"N0CALL\" },\n"
    "  \"settings\": { \"channel\": \"echotest\" },\n"
    "  \"servers\": [ { \"id\": \"el\", \"name\": \"EchoLink\", \"module\": \"echolink-net\", \"host\": \"servers.example.org\",\n"
    "                   \"password\": \"pw\", \"rtp_port\": 45198, \"peer_rtp_port\": 46198, \"colour\": \"green\",\n"
    "                   \"login\": \"plain\", \"proxy_host\": \"proxy.example.org\", \"proxy_port\": 8100, \"proxy_password\": \"PUBLIC\" } ],\n"
    "  \"modes\": { \"echolink\": { \"version\": 1, \"name\": \"Test Op\", \"location\": \"Somewhere\", \"note\": \"kept\", \"accept_calls\": false,\n"
    "    \"contacts\": [ { \"id\": \"echo\", \"name\": \"Echo test\", \"callsign\": \"*echotest*\", \"node\": 9999, \"fav\": true },\n"
    "                    { \"id\": \"nocall\", \"name\": \"No callsign\" } ],\n"
    "    \"channels\": [ { \"id\": \"echotest\", \"number\": 9, \"name\": \"Echo\", \"server\": \"el\", \"contact\": \"echo\" },\n"
    "                    { \"id\": \"ghost\", \"number\": 10, \"name\": \"Nobody\", \"contact\": \"missing\" } ] } } }\n";

static void test_echolink(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("el.json", EL);
    CHECK(cp_load(cp, path("el.json"), err, sizeof err) == 0, "an EchoLink section loads: %s", err);
    CHECK(cp->nmemories == 1 && cp->nel_contacts == 1, "one channel and one contact used: %d %d", cp->nmemories, cp->nel_contacts);
    const struct cp_memory *m = cp_memory_number(cp, 9);
    CHECK(m && !strcmp(m->mode, "echolink") && !strcmp(m->callsign, "*ECHOTEST*") && !strcmp(m->server, "el"), "channel 9 to *ECHOTEST*, upper case");
    CHECK(cp->memory == 9, "settings.channel: %d", cp->memory);
    CHECK(cp->servers[0].port == 5200 && cp->servers[0].rtp_port == 45198 && cp->servers[0].peer_port == 46198, "port 5200 by default, the test ports read");
    CHECK(!strcmp(cp->el_name, "Test Op") && !strcmp(cp->el_location, "Somewhere") && !cp->el_accept, "the name, location, and no calls taken");
    CHECK(cp->servers[0].plain_login && !strcmp(cp->servers[0].proxy_host, "proxy.example.org") && cp->servers[0].proxy_port == 8100 &&
          !strcmp(cp->servers[0].proxy_password, "PUBLIC"), "the old login, and the proxy");
    CHECK(cp->el_contacts[0].node == 9999 && cp_el_contact_find(cp, "*EchoTest*") != NULL, "the node number; found by callsign, any case");
    CHECK(cp_number_taken(cp, 10), "the channel not used still takes its number");
    /* a node with no contact, saved: it is given one */
    struct cp_memory *w = cp_memory_number(cp, 9);
    snprintf(w->callsign, sizeof w->callsign, "N0TST-L");
    CHECK(cp_save(cp, path("el.json")) == 0, "saved");
    const char *out = get("el.json");
    const char *kept[] = {"\"colour\":\"green\"", "\"rtp_port\":45198", "\"peer_rtp_port\":46198", "\"note\":\"kept\"", "\"fav\":true",
                          "\"login\":\"plain\"", "\"proxy_host\":\"proxy.example.org\"", "\"proxy_port\":8100",
                          "\"proxy_password\":\"PUBLIC\"", "\"accept_calls\":false",
                          "\"node\":9999", "\"id\": \"nocall\"", "\"contact\": \"missing\"", "\"name\":\"Test Op\"", "\"location\":\"Somewhere\"",
                          "\"id\":\"el-n0tst-l\",\"name\":\"N0TST-L\",\"callsign\":\"N0TST-L\"", "\"contact\":\"el-n0tst-l\"", NULL};
    for (const char **k = kept; *k; k++) CHECK(strstr(out, *k) != NULL, "kept on save: %s", *k);
    struct codeplug *again = calloc(1, sizeof *again);
    CHECK(cp_load(again, path("el.json"), err, sizeof err) == 0, "the saved file loads: %s", err);
    CHECK(again->nmemories == 1 && again->nel_contacts == 2 && cp_memory_number(again, 9) &&
          !strcmp(cp_memory_number(again, 9)->callsign, "N0TST-L"), "and channel 9 goes to N0TST-L");
    cp_free(again);
    free(again);
    /* a callsign that cannot be one refuses the file; a newer section is kept whole */
    static const char *const bad[] = {"N0 CALL", "N0CALL!", "ABCDEFGHIJKLMNOP", NULL};
    for (int i = 0; bad[i]; i++) {
        char text[400];
        snprintf(text, sizeof text, "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"echolink\": { \"version\": 1,"
                                    " \"contacts\": [ { \"id\": \"x\", \"callsign\": \"%s\" } ] } } }", bad[i]);
        put("elbad.json", text);
        CHECK(cp_load(cp, path("elbad.json"), err, sizeof err) < 0 && !strncmp(err, "bad EchoLink callsign ", 22), "%s refused: %s", bad[i], err);
    }
    put("el9.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"echolink\": { \"version\": 9,"
                    " \"channels\": [ { \"id\": \"x\", \"number\": 4, \"new\": true } ] } } }");
    CHECK(cp_load(cp, path("el9.json"), err, sizeof err) == 0 && cp->nmemories == 0 && cp_number_taken(cp, 4) &&
          !strcmp(cp->note, "EchoLink is from a newer RadioHead: not shown"), "a newer EchoLink section: kept, not used: %s", err);
    CHECK(cp_save(cp, path("el9.json")) == 0 && strstr(get("el9.json"), "\"version\": 9") && strstr(get("el9.json"), "\"new\": true"),
          "and written back whole");
    cp_free(cp);
    free(cp);
}

static const char AS[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 2,\n"
    "  \"station\": { \"callsign\": \"N0CALL\" },\n"
    "  \"servers\": [ { \"id\": \"asl\", \"module\": \"allstar-net\", \"host\": \"api.example.org\", \"password\": \"pw\", \"auth\": \"iax\",\n"
    "                   \"iax_user\": \"radio\", \"token_url\": \"http://127.0.0.1:1/x\" } ],\n"
    "  \"modes\": { \"allstar\": { \"version\": 1, \"client_id\": \"00112233-4455-4677-8899-aabbccddeeff\", \"note\": \"kept\",\n"
    "    \"contacts\": [ { \"id\": \"n2001\", \"name\": \"Test\", \"node\": \"2001\", \"host\": \"192.0.2.1\", \"port\": 4570, \"fav\": 1 },\n"
    "                    { \"id\": \"nonode\", \"name\": \"No number\" } ],\n"
    "    \"channels\": [ { \"id\": \"as1\", \"number\": 31, \"name\": \"Test\", \"server\": \"asl\", \"contact\": \"n2001\" } ] } } }\n";

static void test_allstar(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("as.json", AS);
    CHECK(cp_load(cp, path("as.json"), err, sizeof err) == 0, "an AllStarLink section loads: %s", err);
    const struct cp_memory *m = cp_memory_number(cp, 31);
    CHECK(m && !strcmp(m->mode, "allstar") && !strcmp(m->callsign, "2001") && cp->nas_contacts == 1, "channel 31 to node 2001");
    CHECK(cp->servers[0].as_iax_auth && !strcmp(cp->servers[0].iax_user, "radio") && cp->servers[0].port == 443 &&
          !strcmp(cp->servers[0].token_url, "http://127.0.0.1:1/x"), "the server: a fixed IAX user, port 443 by default, the token address");
    CHECK(!strcmp(cp->as_client_id, "00112233-4455-4677-8899-aabbccddeeff"), "the client id");
    const struct cp_as_contact *k = cp_as_contact_find(cp, "2001");
    CHECK(k && !strcmp(k->host, "192.0.2.1") && k->port == 4570, "the node's own address");
    struct cp_memory *w = cp_memory_number(cp, 31);
    snprintf(w->callsign, sizeof w->callsign, "2002");
    CHECK(cp_save(cp, path("as.json")) == 0, "saved");
    const char *out = get("as.json");
    const char *kept[] = {"\"auth\":\"iax\"", "\"iax_user\":\"radio\"", "\"token_url\":\"http://127.0.0.1:1/x\"", "\"note\":\"kept\"", "\"fav\":1",
                          "\"client_id\":\"00112233-4455-4677-8899-aabbccddeeff\"", "\"host\":\"192.0.2.1\",\"port\":4570", "\"id\": \"nonode\"",
                          "\"id\":\"as-2002\",\"name\":\"2002\",\"node\":\"2002\"", "\"contact\":\"as-2002\"", NULL};
    for (const char **q = kept; *q; q++) CHECK(strstr(out, *q) != NULL, "kept on save: %s", *q);
    put("asbad.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"allstar\": { \"version\": 1,"
                      " \"contacts\": [ { \"id\": \"x\", \"node\": \"20O1\" } ] } } }");
    CHECK(cp_load(cp, path("asbad.json"), err, sizeof err) < 0 && !strcmp(err, "bad AllStarLink node 20O1"), "a node that is not a number: %s", err);
    put("asid.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"allstar\": { \"version\": 1, \"client_id\": \"not one\" } } }");
    CHECK(cp_load(cp, path("asid.json"), err, sizeof err) == 0 && !cp->as_client_id[0], "a client id that is not a UUID is made again");
    put("as9.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"allstar\": { \"version\": 9,"
                    " \"channels\": [ { \"id\": \"x\", \"number\": 4 } ] } } }");
    CHECK(cp_load(cp, path("as9.json"), err, sizeof err) == 0 && cp->nmemories == 0 && cp_number_taken(cp, 4) &&
          !strcmp(cp->note, "AllStarLink is from a newer RadioHead: not shown"), "a newer AllStarLink section: kept, not used");
    cp_free(cp);
    free(cp);
}

static const char YSF[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 2,\n"
    "  \"station\": { \"callsign\": \"N0CALL\" },\n"
    "  \"servers\": [ { \"id\": \"yr\", \"name\": \"YSF\", \"module\": \"ysf-net\", \"host\": \"ysf.example.org\" } ],\n"
    "  \"modes\": { \"ysf\": { \"version\": 1, \"note\": \"kept\",\n"
    "    \"channels\": [ { \"id\": \"y1\", \"number\": 41, \"name\": \"Room\", \"server\": \"yr\", \"fav\": 1 },\n"
    "                    { \"id\": \"y2\", \"number\": 42, \"name\": \"DG\", \"dg_id\": 20 },\n"
    "                    { \"id\": \"y3\", \"number\": 43, \"name\": \"Too high\", \"dg_id\": 120 },\n"
    "                    { \"id\": \"y4\", \"number\": 41, \"name\": \"Twice\" } ] } } }\n";

static void test_ysf(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("ysf.json", YSF);
    CHECK(cp_load(cp, path("ysf.json"), err, sizeof err) == 0, "a YSF section loads: %s", err);
    const struct cp_memory *m = cp_memory_number(cp, 41), *m2 = cp_memory_number(cp, 42), *m3 = cp_memory_number(cp, 43);
    CHECK(m && !strcmp(m->mode, "ysf") && !strcmp(m->server, "yr") && m->dg_id == 0 && !strcmp(m->callsign, "ALL"), "channel 41: to ALL");
    CHECK(m2 && m2->dg_id == 20 && !m2->server[0], "channel 42: DG-ID 20, the active server");
    CHECK(m3 && m3->dg_id == 0, "a DG-ID over 99 is 0");
    CHECK(cp->nmemories == 3 && cp_number_taken(cp, 41), "a number twice: the second kept, not used");
    CHECK(cp->servers[0].port == 42000, "a YSF reflector's port by default: 42000");
    struct cp_memory *w = cp_memory_number(cp, 41);
    w->dg_id = 7;
    CHECK(cp_save(cp, path("ysf.json")) == 0, "saved");
    const char *out = get("ysf.json");
    const char *kept[] = {"\"ysf\":{\"version\":1", "\"id\":\"y1\",\"number\":41,\"name\":\"Room\",\"server\":\"yr\",\"dg_id\":7,\"fav\":1",
                          "\"id\":\"y2\",\"number\":42,\"name\":\"DG\",\"dg_id\":20}", "\"note\":\"kept\"", "\"id\": \"y4\"",
                          "\"module\":\"ysf-net\",\"host\":\"ysf.example.org\",\"port\":42000}", NULL};
    for (const char **q = kept; *q; q++) CHECK(strstr(out, *q) != NULL, "kept on save: %s", *q);
    CHECK(!strstr(out, "\"contact\":\"\""), "no contact for a YSF channel");
    put("ysf9.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"ysf\": { \"version\": 9,"
                     " \"channels\": [ { \"id\": \"x\", \"number\": 4 } ] } } }");
    CHECK(cp_load(cp, path("ysf9.json"), err, sizeof err) == 0 && cp->nmemories == 0 && cp_number_taken(cp, 4) &&
          !strcmp(cp->note, "YSF is from a newer RadioHead: not shown"), "a newer YSF section: kept, not used");
    CHECK(cp_save(cp, path("ysf9.json")) == 0 && strstr(get("ysf9.json"), "\"ysf\":{ \"version\": 9,"), "and written back whole");
    cp_free(cp);
    free(cp);
}

static const char DS[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 2,\n"
    "  \"station\": { \"callsign\": \"N0CALL\" },\n"
    "  \"servers\": [ { \"id\": \"xlx\", \"module\": \"dstar-net\", \"host\": \"xlx.example.org\", \"designator\": \"XLX123\" },\n"
    "                 { \"id\": \"dcs\", \"module\": \"dstar-net\", \"host\": \"dcs.example.org\", \"designator\": \"DCS001\" } ],\n"
    "  \"modes\": { \"dstar\": { \"version\": 1, \"message\": \"Hello there\", \"suffix\": \"T48\", \"note\": \"kept\",\n"
    "    \"channels\": [ { \"id\": \"d1\", \"number\": 51, \"name\": \"XLX C\", \"server\": \"xlx\", \"reflector_module\": \"C\" },\n"
    "                    { \"id\": \"d2\", \"number\": 52, \"name\": \"DCS A\", \"server\": \"dcs\", \"reflector_module\": \"A\", \"ur\": \"n0abc\" },\n"
    "                    { \"id\": \"d3\", \"number\": 53, \"name\": \"No module\", \"server\": \"xlx\" } ] } } }\n";

static void test_dstar(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("ds.json", DS);
    CHECK(cp_load(cp, path("ds.json"), err, sizeof err) == 0, "a D-STAR section loads: %s", err);
    const struct cp_memory *m = cp_memory_number(cp, 51), *m2 = cp_memory_number(cp, 52);
    CHECK(m && !strcmp(m->mode, "dstar") && m->module == 'C' && !strcmp(m->callsign, "CQCQCQ"), "channel 51: module C, UR CQCQCQ");
    CHECK(m2 && m2->module == 'A' && !strcmp(m2->callsign, "N0ABC"), "channel 52: UR upper case");
    CHECK(!cp_memory_number(cp, 53) && cp_number_taken(cp, 53), "a channel with no module: kept, not used");
    CHECK(!cp->servers[0].ds_dcs && cp->servers[0].port == 30001, "XLX: DExtra on 30001 by default");
    CHECK(cp->servers[1].ds_dcs && cp->servers[1].port == 30051, "DCS001: DCS on 30051 by default");
    CHECK(!strcmp(cp->ds_message, "Hello there") && !strcmp(cp->ds_suffix, "T48"), "the message and suffix");
    CHECK(cp_save(cp, path("ds.json")) == 0, "saved");
    const char *out = get("ds.json");
    const char *kept[] = {"\"dstar\":{\"version\":1,\"message\":\"Hello there\",\"suffix\":\"T48\"",
                          "\"id\":\"d1\",\"number\":51,\"name\":\"XLX C\",\"server\":\"xlx\",\"reflector_module\":\"C\"}",
                          "\"reflector_module\":\"A\",\"ur\":\"N0ABC\"", "\"id\": \"d3\"", "\"note\":\"kept\"",
                          "\"designator\":\"XLX123\",\"protocol\":\"dextra\"", "\"designator\":\"DCS001\",\"protocol\":\"dcs\"", NULL};
    for (const char **q = kept; *q; q++) CHECK(strstr(out, *q) != NULL, "kept on save: %s", *q);
    put("ds9.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"dstar\": { \"version\": 9,"
                    " \"channels\": [ { \"id\": \"x\", \"number\": 4 } ] } } }");
    CHECK(cp_load(cp, path("ds9.json"), err, sizeof err) == 0 && cp->nmemories == 0 && cp_number_taken(cp, 4) &&
          !strcmp(cp->note, "D-STAR is from a newer RadioHead: not shown"), "a newer D-STAR section: kept, not used");
    cp_free(cp);
    free(cp);
}

static const char SDR[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 2,\n"
    "  \"servers\": [ { \"id\": \"rx\", \"name\": \"Mine\", \"module\": \"ubersdr\", \"url\": \"http://ubersdr.lan/\", \"password\": \"pw\" } ],\n"
    "  \"modes\": { \"sdr\": { \"version\": 1, \"note\": \"kept\", \"directory\": \"\",\n"
    "    \"channels\": [ { \"id\": \"s1\", \"number\": 61, \"name\": \"FT8\", \"server\": \"rx\", \"frequency\": 7074000, \"demod\": \"USB\", \"bandwidth\": 2700, \"span\": 200000 },\n"
    "                    { \"id\": \"s2\", \"number\": 62, \"name\": \"MW\", \"frequency\": 909000, \"demod\": \"am\" },\n"
    "                    { \"id\": \"s3\", \"number\": 63, \"name\": \"Too high\", \"frequency\": 145500000, \"demod\": \"usb\" },\n"
    "                    { \"id\": \"s4\", \"number\": 64, \"name\": \"FM\", \"frequency\": 7100000, \"demod\": \"fm\" } ] } } }\n";

static void test_sdr(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("sdr.json", SDR);
    CHECK(cp_load(cp, path("sdr.json"), err, sizeof err) == 0, "an SDR section loads: %s", err);
    const struct cp_memory *m = cp_memory_number(cp, 61), *m2 = cp_memory_number(cp, 62);
    CHECK(m && !strcmp(m->mode, "sdr") && m->freq == 7074000 && !strcmp(m->demod, "usb") && m->bandwidth == 2700 && m->span == 200000,
          "channel 61: 7.074 MHz, USB (lower case), 2.7 kHz, a 200 kHz view");
    CHECK(m2 && m2->freq == 909000 && !strcmp(m2->demod, "am") && !m2->bandwidth && !m2->span, "channel 62: AM, the demodulator's own filter");
    CHECK(!cp_memory_number(cp, 63) && cp_number_taken(cp, 63), "above 30 MHz: kept, not used");
    CHECK(!cp_memory_number(cp, 64) && cp_number_taken(cp, 64), "a demodulator this app has not got: kept, not used");
    CHECK(!strcmp(cp->servers[0].url, "http://ubersdr.lan/"), "the receiver's address");
    CHECK(cp->sdr_directory_set && !cp->sdr_directory[0], "an empty directory: no public list");
    CHECK(cp_save(cp, path("sdr.json")) == 0, "saved");
    const char *out = get("sdr.json");
    const char *kept[] = {"\"module\":\"ubersdr\",\"host\":\"\",\"port\":62031,\"password\":\"pw\",\"url\":\"http://ubersdr.lan/\"",
                          "\"sdr\":{\"version\":1,\"directory\":\"\"", "\"frequency\":7074000,\"demod\":\"usb\",\"bandwidth\":2700,\"span\":200000}",
                          "\"frequency\":909000,\"demod\":\"am\"}", "\"id\": \"s3\"", "\"id\": \"s4\"", "\"note\":\"kept\"", NULL};
    for (const char **q = kept; *q; q++) CHECK(strstr(out, *q) != NULL, "kept on save: %s", *q);
    cp_free(cp);
    free(cp);
}

/* settings.codecs: who does each codec */
static const char CODECS[] =
    "{ \"format\": \"radio-codeplug\", \"version\": 2,\n"
    "  \"settings\": { \"codecs\": { \"dmr-ambe\": \"radiohead.fakecodec\", \"dstar-ambe\": \"device\", \"codec2-3200\": \"auto\", \"newcodec\": \"x\" } } }\n";

static void test_codecs(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("codecs.json", CODECS);
    CHECK(cp_load(cp, path("codecs.json"), err, sizeof err) == 0, "settings.codecs loads: %s", err);
    CHECK(!strcmp(cp_codec_use(cp, "dmr-ambe"), "radiohead.fakecodec"), "DMR's AMBE: a module by id");
    CHECK(!strcmp(cp_codec_use(cp, "dstar-ambe"), "device"), "D-STAR's AMBE: the device");
    CHECK(!strcmp(cp_codec_use(cp, "codec2-3200"), ""), "auto is the same as missing");
    CHECK(!strcmp(cp_codec_use(cp, "nothing"), ""), "a codec it has no say over: auto");
    CHECK(cp_save(cp, path("codecs.json")) == 0, "saved");
    const char *out = get("codecs.json");
    CHECK(strstr(out, "\"codecs\":{\"dmr-ambe\":\"radiohead.fakecodec\",\"dstar-ambe\":\"device\",\"newcodec\":\"x\"}") != NULL,
          "written back, auto left out, an unknown codec kept: %s", out);
    cp_free(cp);
    memset(cp, 0, sizeof *cp);
    put("codecs2.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"settings\": { \"codecs\": { \"codec2-3200\": \"device\" } } }\n");
    CHECK(cp_load(cp, path("codecs2.json"), err, sizeof err) < 0 && strstr(err, "codec2-3200"), "Codec2 by the device: refused (%s)", err);
    cp_free(cp);
    memset(cp, 0, sizeof *cp);
    put("codecs3.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"settings\": { \"tx_timeout\": 60 } }\n");
    CHECK(cp_load(cp, path("codecs3.json"), err, sizeof err) == 0 && cp_save(cp, path("codecs3.json")) == 0 && !strstr(get("codecs3.json"), "codecs"),
          "none chosen: no codecs written");
    cp_free(cp);
    free(cp);
}

/* zones: read as channel numbers, a channel in more than one; settings.zone; written back as they came */
static void test_zones(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("zones.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"settings\": { \"zone\": \"b\" },"
        " \"servers\": [ { \"id\": \"m\", \"module\": \"mmdvm-net\", \"host\": \"h\" } ],"
        " \"modes\": { \"dmr\": { \"version\": 1, \"contacts\": [ { \"id\": \"tg\", \"call\": \"group\", \"number\": 9 } ],"
        " \"channels\": [ { \"id\": \"c1\", \"number\": 1, \"name\": \"One\", \"server\": \"m\", \"slot\": 2, \"contact\": \"tg\" },"
        " { \"id\": \"c2\", \"number\": 2, \"name\": \"Two\", \"server\": \"m\", \"slot\": 2, \"contact\": \"tg\" },"
        " { \"id\": \"c3\", \"number\": 3, \"name\": \"Three\", \"server\": \"m\", \"slot\": 2, \"contact\": \"tg\" } ] } },"
        " \"zones\": [ { \"id\": \"a\", \"name\": \"Alpha\", \"channels\": [\"c3\", \"c1\", \"gone\", \"c1\"], \"colour\": \"red\" },"
        " { \"id\": \"b\", \"channels\": [\"c1\", \"c2\"] }, { \"id\": \"a\", \"channels\": [] }, { \"name\": \"no id\" } ] }\n");
    CHECK(cp_load(cp, path("zones.json"), err, sizeof err) == 0, "zones load: %s", err);
    CHECK(cp->nzones == 2, "two zones: the one with an id twice and the one with none are passed over (%d)", cp->nzones);
    CHECK(!strcmp(cp->zones[0].name, "Alpha") && !strcmp(cp->zones[1].name, "b"), "named, or by id");
    CHECK(cp->zones[0].n == 2 && cp->zones[0].numbers[0] == 3 && cp->zones[0].numbers[1] == 1,
          "in the zone's order; a channel not in the file left out, one twice once");
    CHECK(cp->zone == 1, "settings.zone: the zone in use");
    CHECK(cp_in_zone(cp, 0, 1) && cp_in_zone(cp, 1, 1), "a channel in two zones");
    CHECK(!cp_in_zone(cp, 1, 3) && cp_in_zone(cp, -1, 3), "not in b; every channel in none");
    cp->zone = 0;
    CHECK(cp_save(cp, path("zones.json")) == 0, "saved");
    const char *out = get("zones.json");
    CHECK(strstr(out, "\"zone\":\"a\"") != NULL, "the zone in use written: %s", out);
    CHECK(strstr(out, "\"zones\":[ { \"id\": \"a\", \"name\": \"Alpha\", \"channels\": [\"c3\", \"c1\", \"gone\", \"c1\"], \"colour\": \"red\" }, { \"id\": \"b\"") != NULL,
          "zones written back as they came: %s", out);
    cp->zone = -1;
    CHECK(cp_save(cp, path("zones.json")) == 0 && !strstr(get("zones.json"), "\"zone\":"), "every channel: no settings.zone");
    cp_free(cp);
    free(cp);
}

/* a station heard, added as a contact of its mode (cp_add_contact) */
static void test_add_contact(void)
{
    struct codeplug *cp = calloc(1, sizeof *cp);
    char err[128] = "";
    put("add.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"dmr\": { \"version\": 1, "
        "\"contacts\": [ { \"id\": \"pc-2340099\", \"name\": \"Taken\", \"call\": \"group\", \"number\": 2340099 } ] } } }\n");
    CHECK(cp_load(cp, path("add.json"), err, sizeof err) == 0, "loads: %s", err);
    CHECK(cp_add_contact(cp, "dmr", CP_PRIVATE, 2340099, NULL, "XX0ZZZ Zed") == 0, "a DMR caller added");
    CHECK(cp_add_contact(cp, "dmr", CP_PRIVATE, 2340099, NULL, "Again") == 1, "the same caller again: already there");
    CHECK(cp_add_contact(cp, "dmr", CP_PRIVATE, 0, NULL, NULL) == -2, "no id: refused");
    CHECK(cp_add_contact(cp, "m17", 0, 0, "N0BOB", "") == 0, "an M17 caller added, with no M17 section before");
    CHECK(cp_add_contact(cp, "m17", 0, 0, "n0bob", NULL) == 1, "M17 callsigns match whatever their case");
    CHECK(cp_add_contact(cp, "echolink", 0, 0, "*ECHOTEST*", "Echo") == 0, "an EchoLink node added");
    CHECK(cp_add_contact(cp, "allstar", 0, 0, "2000", "Node 2000") == 0, "an AllStarLink node added");
    CHECK(cp_add_contact(cp, "allstar", 0, 0, "20a0", NULL) == -2, "an AllStarLink node is a number");
    CHECK(cp_add_contact(cp, "ysf", 0, 0, "N0BOB", NULL) == -2, "YSF has no contacts");
    CHECK(cp_save(cp, path("add.json")) == 0, "saved");
    const char *out = get("add.json");
    CHECK(strstr(out, "{\"id\":\"pc-2340099-2\",\"name\":\"XX0ZZZ Zed\",\"call\":\"private\",\"number\":2340099}") != NULL,
          "the DMR contact, with an id of its own beside the one taken: %s", out);
    CHECK(strstr(out, "\"id\":\"m17-n0bob\",\"name\":\"N0BOB\",\"callsign\":\"N0BOB\"") != NULL, "the M17 contact, named by its callsign: %s", out);
    CHECK(strstr(out, "\"id\":\"el-echotest\",\"name\":\"Echo\",\"callsign\":\"*ECHOTEST*\"") != NULL, "the EchoLink contact: %s", out);
    CHECK(strstr(out, "\"id\":\"as-2000\"") != NULL && strstr(out, "\"node\":\"2000\"") != NULL, "the AllStarLink contact: %s", out);
    cp_free(cp);
    memset(cp, 0, sizeof *cp);
    put("add2.json", "{ \"format\": \"radio-codeplug\", \"version\": 2, \"modes\": { \"dmr\": { \"version\": 9, \"contacts\": [] } } }\n");
    CHECK(cp_load(cp, path("add2.json"), err, sizeof err) == 0, "a newer DMR section loads: %s", err);
    CHECK(cp_add_contact(cp, "dmr", CP_PRIVATE, 2340099, NULL, NULL) == -2, "a section kept from a newer app is not added to");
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
    test_m17();
    test_echolink();
    test_allstar();
    test_ysf();
    test_dstar();
    test_sdr();
    test_codecs();
    test_add_contact();
    test_zones();
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) { /* a temporary folder left behind */ }
    printf("test_codeplug: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
