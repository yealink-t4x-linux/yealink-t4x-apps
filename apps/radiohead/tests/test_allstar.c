// SPDX-License-Identifier: AGPL-3.0-or-later
/* AllStarLink as an app (allstar.c): G.711 against ITU-T's values, the names
 * and numbers App Authentication takes, its request and answers, a DNS SRV
 * answer read with its names compressed, app_rpt's text frames, and the IAX2
 * client driven frame by frame as a node would (as the owner's esp32-allstar
 * tests do). Run by make check (test-allstar). */
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include "../allstar.h"

static int checks, failed;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* what the client sends, kept for the test to look at */
static uint8_t sent[64][600];
static int sent_len[64], nsent;
static enum iax_state last_state;
static char last_why[96], last_text[128];
static int voice_frames, keyed = -1;

static void t_send(void *ctx, const uint8_t *d, int len) { (void)ctx; if (nsent < 64) { memcpy(sent[nsent], d, (size_t)len); sent_len[nsent++] = len; } }
static void t_state(void *ctx, enum iax_state st, const char *why) { (void)ctx; last_state = st; snprintf(last_why, sizeof last_why, "%s", why); }
static void t_voice(void *ctx, uint32_t f, const uint8_t *d, int len) { (void)ctx; (void)f; (void)d; if (len == 160) voice_frames++; }
static void t_key(void *ctx, int k) { (void)ctx; keyed = k; }
static void t_text(void *ctx, const char *t, int len) { (void)ctx; snprintf(last_text, sizeof last_text, "%.*s", len, t); }

/* a frame from the node: full, with its call number 0x0123 */
static int node_frame(uint8_t *f, uint16_t dst, uint8_t oseq, uint8_t iseq, int type, int sub, const uint8_t *p, int n)
{
    f[0] = 0x81; f[1] = 0x23;
    f[2] = (uint8_t)(dst >> 8); f[3] = (uint8_t)dst;
    f[4] = 0; f[5] = 0; f[6] = 0; f[7] = 50;
    f[8] = oseq; f[9] = iseq; f[10] = (uint8_t)type; f[11] = (uint8_t)sub;
    if (n) memcpy(f + 12, p, (size_t)n);
    return 12 + n;
}

/* an information element's value in a frame we sent, as text */
static int has_ie(const uint8_t *f, int len, int type, const char *want)
{
    for (int i = 12; i + 2 <= len && i + 2 + f[i + 1] <= len; i += 2 + f[i + 1])
        if (f[i] == type && (int)strlen(want) == f[i + 1] && !memcmp(f + i + 2, want, (size_t)f[i + 1])) return 1;
    return 0;
}

int main(void)
{
    /* G.711: ITU-T's values at the ends and the middle, and the round trip */
    CHECK(as_ulaw(0) == 0xFF, "mu-law zero: %02x", as_ulaw(0));
    CHECK(as_ulaw(32767) == 0x80 && as_ulaw(-32768) == 0x00, "mu-law full scale: %02x %02x", as_ulaw(32767), as_ulaw(-32768));
    CHECK(as_unulaw(0x80) == 32124 && as_unulaw(0x00) == -32124 && as_unulaw(0xFF) == 0, "mu-law decoded: %d", as_unulaw(0x80));
    CHECK(as_alaw(0) == 0xD5 && as_unalaw(0xD5) == 8 && as_unalaw(0x55) == -8, "A-law zero: %02x %d", as_alaw(0), as_unalaw(0xD5));
    int worst = 0;
    for (int s = -32768; s < 32768; s += 37) {
        int u = as_unulaw(as_ulaw((int16_t)s)), d = u - s;
        if (d < 0) d = -d;
        int lim = (s < 0 ? -s : s) / 16 + 8;   /* the step at that level */
        if (d > lim && d - lim > worst) worst = d - lim;
    }
    CHECK(worst == 0, "mu-law round trip within a step: over by %d", worst);
    for (int b = 0; b < 256; b++) CHECK(as_ulaw(as_unulaw((uint8_t)b)) == b || (b == 0x7F && as_ulaw(as_unulaw(0x7F)) == 0xFF), "mu-law byte %02x stays", b);

    /* names and numbers */
    CHECK(as_callsign_ok("N0CALL") && !as_callsign_ok("N0CALL-1") && !as_callsign_ok(""), "callsigns: letters and digits");
    CHECK(as_node_ok("2001") && as_node_ok("1999999") && !as_node_ok("12345678") && !as_node_ok("20a1") && !as_node_ok(""), "node numbers");
    uint8_t r[16];
    char u[37];
    for (int i = 0; i < 16; i++) r[i] = (uint8_t)(i * 17);
    as_uuid4(r, u);
    CHECK(!strcmp(u, "00112233-4455-4677-8899-aabbccddeeff") && as_uuid_ok(u), "a version 4 UUID: %s", u);
    CHECK(!as_uuid_ok("00112233-4455-1677-8899-aabbccddeeff") && !as_uuid_ok("00112233445546778899aabbccddeeff"), "not one");

    /* App Authentication */
    char b[600], tok[80], why[96];
    int n = as_token_request(b, sizeof b, "N0CALL", "pa\"ss\\word", "00112233-4455-4677-8899-aabbccddeeff");
    CHECK(n > 0 && !strcmp(b, "{\"username\":\"N0CALL\",\"password\":\"pa\\\"ss\\\\word\",\"client-id\":\"00112233-4455-4677-8899-aabbccddeeff\"}"),
          "the request, escaped: %s", b);
    const char *ok = "{\"status\": true, \"auth-token\": \"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}";
    CHECK(as_token_parse(ok, (int)strlen(ok), tok, sizeof tok, why, sizeof why) == 0 && strlen(tok) == 64, "a token: %s", tok);
    const char *no = "{\"status\":false,\"error\":\"bad credentials\"}";
    CHECK(as_token_parse(no, (int)strlen(no), tok, sizeof tok, why, sizeof why) < 0 && !tok[0], "refused: %s", why);
    const char *odd = "{\"status\":\"true\",\"auth-token\":\"x\"}";
    CHECK(as_token_parse(odd, (int)strlen(odd), tok, sizeof tok, why, sizeof why) < 0, "status must be true, not \"true\"");
    CHECK(as_token_parse("<html>", 6, tok, sizeof tok, why, sizeof why) < 0, "not JSON");
    const char *none = "{\"status\":true}";
    CHECK(as_token_parse(none, (int)strlen(none), tok, sizeof tok, why, sizeof why) < 0, "no token: %s", why);

    /* DNS: the SRV name, and an answer with the SRV, its target compressed, and the target's A */
    char name[128];
    as_srv_name("2001", name, sizeof name);
    CHECK(!strcmp(name, "_iax._udp.2001.nodes.allstarlink.org"), "the SRV name: %s", name);
    static const uint8_t ans[] = {
        0x12, 0x34, 0x81, 0x80, 0, 1, 0, 2, 0, 0, 0, 1,
        /* the question, at 12: _iax._udp.2001.nodes.allstarlink.org SRV IN */
        4, '_', 'i', 'a', 'x', 4, '_', 'u', 'd', 'p', 4, '2', '0', '0', '1', 5, 'n', 'o', 'd', 'e', 's',
        11, 'a', 'l', 'l', 's', 't', 'a', 'r', 'l', 'i', 'n', 'k', 3, 'o', 'r', 'g', 0, 0, 33, 0, 1,
        /* answer 1: priority 20, weight 5, port 4570, target "b" + the name at 27 (nodes.allstarlink.org) */
        0xC0, 12, 0, 33, 0, 1, 0, 0, 0, 60, 0, 10, 0, 20, 0, 5, 0x11, 0xDA, 1, 'b', 0xC0, 27,
        /* answer 2: priority 10, weight 1, port 4569, target "a.nodes.allstarlink.org" */
        0xC0, 12, 0, 33, 0, 1, 0, 0, 0, 60, 0, 10, 0, 10, 0, 1, 0x11, 0xD9, 1, 'a', 0xC0, 27,
        /* additional: a.nodes.allstarlink.org A 192.0.2.44 */
        1, 'a', 0xC0, 27, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 44};
    char target[256];
    int port = 0;
    struct in_addr ip;
    CHECK(as_srv_parse(ans, (int)sizeof ans, target, sizeof target, &port, &ip) == 1 && !strcmp(target, "a.nodes.allstarlink.org") && port == 4569,
          "the best SRV, lowest priority: %s:%d", target, port);
    CHECK(ip.s_addr == htonl(0xC000022C), "and the target's address from the answer");
    uint8_t nx[sizeof ans];
    memcpy(nx, ans, sizeof ans);
    nx[3] = 0x83;   /* NXDOMAIN */
    CHECK(as_srv_parse(nx, (int)sizeof nx, target, sizeof target, &port, &ip) == 0, "no such node");
    memcpy(nx, ans, sizeof ans);
    nx[sizeof ans - 5] = 0xFF;   /* the A record's length runs past the end */
    nx[sizeof ans - 6] = 0x40;
    CHECK(as_srv_parse(nx, (int)sizeof nx, target, sizeof target, &port, &ip) < 0, "cut short");
    static const uint8_t loop[] = {0, 0, 0x81, 0x80, 0, 1, 0, 0, 0, 0, 0, 0, 0xC0, 12, 0, 33, 0, 1};
    CHECK(as_srv_parse(loop, (int)sizeof loop, target, sizeof target, &port, &ip) < 0, "a name pointing at itself");

    /* app_rpt's text */
    CHECK(as_text_kind("!NEWKEY1!", 10) == AS_TEXT_NEWKEY1 && as_text_kind("!NEWKEY!", 8) == AS_TEXT_NEWKEY, "the handshakes, a NUL after");
    CHECK(as_text_kind("!!DISCONNECT!!", 14) == AS_TEXT_DISCONNECT && as_text_kind("L T2001,R2002", 13) == AS_TEXT_LINKS &&
          as_text_kind("K 1", 3) == AS_TEXT_OTHER, "disconnect, the link list, others");

    /* IAX2: MD5 authentication, as RFC 5456 has it */
    char md[33];
    iax_md5_result("1234567890", 10, "allstar", md);
    CHECK(strlen(md) == 32, "an MD5 result");

    /* the client, a call from start to end */
    struct iax x;
    memset(&x, 0, sizeof x);
    x.send = t_send; x.on_state = t_state; x.on_voice = t_voice; x.on_key = t_key; x.on_text = t_text;
    struct iax_cfg c;
    memset(&c, 0, sizeof c);
    snprintf(c.username, sizeof c.username, "allstar-public");
    snprintf(c.secret, sizeof c.secret, "allstar");
    snprintf(c.calling_name, sizeof c.calling_name, "TOKEN/N0CALL");
    snprintf(c.calling_number, sizeof c.calling_number, "2001");
    c.format = AS_FMT_ULAW;
    iax_connect(&x, &c, 0x0045, 1000);
    CHECK(last_state == IAX_CONNECTING && nsent == 1, "NEW sent");
    CHECK(sent[0][0] == 0x80 && sent[0][1] == 0x45 && sent[0][10] == 6 && sent[0][11] == 1 && sent[0][8] == 0, "a full frame, IAX NEW, sequence 0");
    CHECK(has_ie(sent[0], sent_len[0], 6, "allstar-public") && has_ie(sent[0], sent_len[0], 4, "TOKEN/N0CALL") && has_ie(sent[0], sent_len[0], 2, "2001"),
          "the user, calling name and calling number");
    CHECK(has_ie(sent[0], sent_len[0], 54, ""), "and an empty call token, asking for one");
    uint8_t f[600], ies[64];
    int k = 0;
    ies[k++] = 54; ies[k++] = 5; memcpy(ies + k, "ABCDE", 5); k += 5;
    n = node_frame(f, 0x45, 0, 0, 6, 40, ies, k);
    f[0] = 0x80; f[1] = 0;   /* a CALLTOKEN comes from no call */
    iax_datagram(&x, f, n, 1010);
    CHECK(nsent == 2 && sent[1][11] == 1 && sent[1][8] == 0 && has_ie(sent[1], sent_len[1], 54, "ABCDE"), "NEW again, with the token, sequence 0 again");
    /* AUTHREQ with MD5 */
    k = 0;
    ies[k++] = 14; ies[k++] = 2; ies[k++] = 0; ies[k++] = 2;
    ies[k++] = 15; ies[k++] = 10; memcpy(ies + k, "1234567890", 10); k += 10;
    n = node_frame(f, 0x45, 0, 1, 6, 8, ies, k);
    iax_datagram(&x, f, n, 1020);
    CHECK(last_state == IAX_AUTH, "authenticating");
    CHECK(nsent == 4 && sent[2][10] == 6 && sent[2][11] == 4 && sent[3][11] == 9 && has_ie(sent[3], sent_len[3], 16, md),
          "ACK, then AUTHREP with the MD5 of challenge and secret");
    /* ACCEPT, ulaw */
    k = 0;
    ies[k++] = 9; ies[k++] = 4; ies[k++] = 0; ies[k++] = 0; ies[k++] = 0; ies[k++] = 4;
    n = node_frame(f, 0x45, 1, 2, 6, 7, ies, k);
    iax_datagram(&x, f, n, 1030);
    CHECK(last_state == IAX_UP && x.format == AS_FMT_ULAW, "up");
    /* a duplicate of the ACCEPT: acknowledged again, not acted on twice */
    nsent = 0;
    iax_datagram(&x, f, n, 1031);
    CHECK(nsent == 1 && sent[0][11] == 4, "a frame sent again is acknowledged again");
    /* voice out: keyed, a full frame, then mini frames 20 ms apart */
    nsent = 0;
    iax_key(&x, 1, 1040);
    uint8_t g[160];
    memset(g, 0xFF, sizeof g);
    iax_voice(&x, g, 160, 1040);
    iax_voice(&x, g, 160, 1060);
    iax_voice(&x, g, 160, 1080);
    CHECK(nsent == 4 && sent[0][10] == 4 && sent[0][11] == 12, "RADIO_KEY");
    CHECK(sent[1][0] & 0x80 && sent[1][10] == 2 && sent[1][11] == 0x82 && sent_len[1] == 172, "a full voice frame, ulaw");
    CHECK(!(sent[2][0] & 0x80) && sent_len[2] == 164 && ((sent[3][2] << 8 | sent[3][3]) - (sent[2][2] << 8 | sent[2][3])) == 20,
          "then mini frames, 20 ms apart");
    nsent = 0;
    iax_key(&x, 0, 1100);
    CHECK(nsent == 1 && sent[0][11] == 13, "RADIO_UNKEY");
    /* in: the node's key, text, voice; a PING answered with PONG */
    n = node_frame(f, 0x45, 2, x.oseq, 4, 12, NULL, 0);
    iax_datagram(&x, f, n, 1200);
    CHECK(keyed == 1, "the node keyed");
    n = node_frame(f, 0x45, 3, x.oseq, 7, 0, (const uint8_t *)"!NEWKEY1!", 10);
    iax_datagram(&x, f, n, 1210);
    CHECK(!strncmp(last_text, "!NEWKEY1!", 9), "its text: %s", last_text);
    n = node_frame(f, 0x45, 4, x.oseq, 2, 0x82, g, 160);
    iax_datagram(&x, f, n, 1220);
    uint8_t m[164] = {0x01, 0x23, 0, 70};
    memcpy(m + 4, g, 160);
    iax_datagram(&x, m, 164, 1240);
    CHECK(voice_frames == 2, "voice, a full frame and a mini frame: %d", voice_frames);
    nsent = 0;
    n = node_frame(f, 0x45, 5, x.oseq, 6, 2, NULL, 0);
    iax_datagram(&x, f, n, 1250);
    CHECK(nsent == 2 && sent[1][11] == 3, "PING: ACK and PONG");
    /* nothing acknowledged: sent again with R set, then given up */
    nsent = 0;
    for (uint32_t t = 1300; t < 40000 && x.state == IAX_UP; t += 250) iax_poll(&x, t);
    CHECK(x.state == IAX_CLOSED, "closed when the node stops answering: %s", last_why);
    int resent = 0;
    for (int i = 0; i < nsent; i++) if (sent[i][0] & 0x80 && sent[i][2] & 0x80) resent++;
    CHECK(resent > 0, "frames sent again marked R: %d", resent);
    /* the hangup */
    nsent = 0;
    iax_connect(&x, &c, 0x0046, 50000);
    k = 0;
    ies[k++] = 9; ies[k++] = 4; ies[k++] = 0; ies[k++] = 0; ies[k++] = 0; ies[k++] = 4;
    n = node_frame(f, 0x46, 0, 1, 6, 7, ies, k);
    iax_datagram(&x, f, n, 50010);
    CHECK(x.state == IAX_UP, "up again, with no token or password asked");
    nsent = 0;
    iax_hangup(&x, 50020);
    CHECK(x.state == IAX_CLOSING && nsent == 1 && sent[0][11] == 5, "HANGUP");
    n = node_frame(f, 0x46, 1, x.oseq, 6, 4, NULL, 0);
    iax_datagram(&x, f, n, 50030);
    CHECK(x.state == IAX_CLOSED, "closed when it is acknowledged");
    /* a REJECT says why */
    iax_connect(&x, &c, 0x0047, 60000);
    k = 0;
    ies[k++] = 22; ies[k++] = 9; memcpy(ies + k, "Bad token", 9); k += 9;
    n = node_frame(f, 0x47, 0, 1, 6, 6, ies, k);
    iax_datagram(&x, f, n, 60010);
    CHECK(x.state == IAX_CLOSED && strstr(last_why, "Bad token"), "refused: %s", last_why);

    printf("test_allstar: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
