// SPDX-License-Identifier: AGPL-3.0-or-later
/* rfcheck: a RadioFoundry radio on a serial port, through the same link the
 * RadioHead app uses (rfoundry.c, rfppp.c), and nothing else: what it is, what
 * its view says, and what it does when asked. For a real radio on the phone
 * (the programming cable's port), the emulator (DM32EMU --uart-pty), or the
 * stand-in (tools/rfradio). Steps run in order once the link is up:
 *
 *   up | down               the next or previous channel in the zone
 *   pos N                   zone position N (from 1, as the radio shows it)
 *   zone N                  zone N (from 1)
 *   vfo MHZ                 the VFO, e.g. 145.525
 *   tg N | private N        DMR talk target
 *   power | squelch [+|-]   a step
 *   listen S                S seconds: what it hears (keyup, frames, level)
 *   tone S                  S seconds of a 1 kHz tone with keyup (it transmits: only where that is allowed)
 *   wait S                  S seconds, printing the view when it changes
 *
 *   rfcheck PORT [STEP...]          e.g. rfcheck /dev/ttyUSB0 view up wait 2
 * Exit status: 0 if the link came up and every step was answered. */
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "../rfoundry.h"

static struct rf L;
static int cos_on, frames, changed;
static double energy;
static long samples;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void on_link(void *c, enum rf_state st, const char *w) { (void)c; printf("link: %s (%s)\n", rf_state_name(st), w ? w : ""); fflush(stdout); }
static void on_view(void *c) { (void)c; changed = 1; }
static void on_cos(void *c, int on) { (void)c; if (on) cos_on++; printf("keyup %s\n", on ? "on: hearing something" : "off"); fflush(stdout); }
static void on_pcm(void *c, const int16_t *p, int n)
{
    (void)c;
    frames++;
    for (int i = 0; i < n; i++) energy += (double)p[i] * p[i];
    samples += n;
}

static void run(int ms)
{
    long long end = now_ms() + ms;
    while (now_ms() < end && L.state != RF_FAILED) {
        rf_read(&L, now_ms());
        rf_tick(&L, now_ms());
        usleep(2000);
    }
}

static void show(void)
{
    const struct rf_view *v = &L.view;
    char f[24], t[24];
    rf_mhz(v->rx_hz, f, sizeof f);
    rf_mhz(v->tx_hz, t, sizeof t);
    printf("view: %s, %s  zone %d/%d \"%s\" position %d/%d, channel %d \"%s\"%s\n", v->state, v->mode, v->zone_index + 1, v->zone_count,
           v->zone_name, v->zone_pos + 1, v->zone_size, v->channel_number, v->channel_name, v->vfo ? " (VFO)" : "");
    printf("      rx %s tx %s MHz, power %s, squelch %d, monitor %d, %d dBm, can_tx %d, tx_deny %s\n", f, t, v->power_name,
           v->squelch, v->monitor, v->rssi_dbm, v->can_tx, v->tx_deny);
    if (!strcmp(v->mode, "dmr")) printf("      talk target %s%u %s\n", v->target_private ? "private " : "TG ", v->target_id, v->target_name);
    if (v->call_have) printf("      call: %u %s to %u %s\n", v->call_src, v->call_src_name, v->call_dst, v->call_dst_name);
    if (v->battery_pct >= 0) printf("      battery %d%%\n", v->battery_pct);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: rfcheck PORT [STEP...]\n"); return 2; }
    int fd = open(argv[1], O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) { perror(argv[1]); return 1; }
    L.on_link = on_link; L.on_view = on_view; L.on_cos = on_cos; L.on_pcm = on_pcm;
    long long t0 = now_ms();
    rf_start(&L, fd, now_ms());
    while (now_ms() - t0 < 45000 && !(L.state == RF_UP && L.view.have) && L.state != RF_FAILED) run(50);
    if (L.state != RF_UP) { printf("FAILED: %s\n", L.why); return 1; }
    printf("radiohead: %s %s, DMR ID %u, at %s; up in %lld ms\n", L.board, L.version, L.dmr_id, L.why, now_ms() - t0);
    run(2500);
    show();
    int bad = 0;
    for (int i = 2; i < argc && L.state == RF_UP; i++) {
        const char *s = argv[i], *a = i + 1 < argc ? argv[i + 1] : "";
        printf("> %s%s%s\n", s, strchr("pzvtplw", s[0]) && strcmp(s, "view") ? " " : "", strchr("pzvtplw", s[0]) && strcmp(s, "view") ? a : "");
        changed = 0;
        if (!strcmp(s, "view")) { show(); continue; }
        else if (!strcmp(s, "up") || !strcmp(s, "down")) rf_radio8(&L, RF_OP_CHANNEL_STEP, !strcmp(s, "up") ? 1 : -1);
        else if (!strcmp(s, "pos")) { rf_radio16(&L, RF_OP_ZONE_POS, (unsigned)(atoi(a) - 1)); i++; }
        else if (!strcmp(s, "zone")) { rf_radio16(&L, RF_OP_ZONE, (unsigned)(atoi(a) - 1)); i++; }
        else if (!strcmp(s, "vfo")) { rf_radio32(&L, RF_OP_VFO_SET, (uint32_t)llround(atof(a) * 1e6)); i++; }
        else if (!strcmp(s, "tg")) { rf_radio32(&L, RF_OP_DMR_TARGET, (uint32_t)atoi(a)); i++; }
        else if (!strcmp(s, "private")) { rf_radio32(&L, RF_OP_DMR_TARGET, (uint32_t)atoi(a) | 1u << 24); i++; }
        else if (!strcmp(s, "power")) { rf_radio8(&L, RF_OP_POWER, 1); }
        else if (!strcmp(s, "squelch")) { rf_radio8(&L, RF_OP_SQUELCH, a[0] == '-' ? -1 : 1); if (a[0] == '+' || a[0] == '-') i++; }
        else if (!strcmp(s, "listen") || !strcmp(s, "wait")) {
            int sec = atoi(a);
            i++;
            frames = cos_on = 0; energy = 0; samples = 0;
            for (int k = 0; k < sec * 4; k++) { run(250); if (changed && !strcmp(s, "wait")) { show(); changed = 0; } }
            if (!strcmp(s, "listen"))
                printf("heard: keyup %d times, %d frames, rms %.0f\n", cos_on, frames, samples ? sqrt(energy / samples) : 0);
            continue;
        } else if (!strcmp(s, "tone")) {
            int sec = atoi(a);
            i++;
            long long t = now_ms();
            for (int k = 0; k < sec * 50 && L.state == RF_UP; k++) {
                int16_t pcm[160];
                for (int j = 0; j < 160; j++) pcm[j] = (int16_t)(8000 * sin(2 * M_PI * 1000 * (k * 160 + j) / 8000.0));
                rf_send(&L, pcm);
                t += 20;
                while (now_ms() < t) { rf_read(&L, now_ms()); rf_tick(&L, now_ms()); usleep(1000); }
            }
            rf_send(&L, NULL);
            printf("sent %d frames with keyup\n", sec * 50);
            run(1500);
            show();
            continue;
        } else { printf("unknown step %s\n", s); bad = 1; continue; }
        run(1800);
        show();
    }
    printf("done: link %s\n", rf_state_name(L.state));
    rf_stop(&L);
    usleep(300000);
    close(fd);
    return L.state == RF_CLOSED && !bad ? 0 : 1;
}
