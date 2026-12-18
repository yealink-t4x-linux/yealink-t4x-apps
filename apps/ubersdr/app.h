/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ubersdr: the shared types and the interfaces between the parts.
 * The receiver does the DSP; this app is the client.
 */
#ifndef UBERSDR_APP_H
#define UBERSDR_APP_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include "t48.h"
#include "sdr.h"

#define UBER_MAX_INSTANCES 160
#define UBER_UA "t48s-ubersdr/0.1"

typedef struct uber_instance {
    char name[64];
    char callsign[16];
    char location[64];
    char url[240];          /* base URL, http:// or https://, no trailing slash needed */
    char host[128];
    int port;
    int tls;
    double distance_km;
    double bearing;
    int load_ok;
    int available;
    int max_clients;
    int max_session;
    int mine;               /* the My receiver row */
} uber_instance;

typedef struct uber_list {
    pthread_mutex_t lock;
    uber_instance items[UBER_MAX_INSTANCES];
    int n;
    int loading;
    int done;
    char error[128];
} uber_list;

/* ---------- the receiver: the SDR library (lib/sdr/sdr.h) ---------- */
/* The spectrum store, the waterfall, the tuner and the UberSDR session are
 * shared with other apps there; what is left here is this app's own. */

/* ---------- the audio: the sink the session plays into ---------- */

typedef struct audio {
    pthread_mutex_t lock;
    int open;               /* the sound ring is open */
    int muted;
    int volume;             /* 0 to 16 */
    int have_power;
    float power_db;         /* from the audio header */
    float noise_db;
    int dry;                /* times the ring ran out, for the log */
    int packets;
} audio;

int audio_init(audio *a);
void audio_close(audio *a);
/* Where the session's sound and levels go: the phone's sound ring, at its
 * 16 kHz, with this app's volume and mute. */
sdr_sink audio_sink(audio *a);
void audio_set_volume(audio *a, int volume);
void audio_set_mute(audio *a, int muted);

/* ---------- the instance list ---------- */

int instances_fetch(const char *directory, const char *cache, uber_list *list);
int instances_parse(const char *json, size_t len, uber_list *list);
void instances_mine(uber_list *list, const char *url);

#endif
