// SPDX-License-Identifier: AGPL-3.0-or-later
/* onvif: a camera's events over ONVIF PullPoint (ONVIF Event Service, WS-BaseNotification).
 * The phone makes every connection: it subscribes, then asks again and again
 * with a long-held request, which the camera answers as soon as something
 * happens. Plain SOAP over HTTP (ONVIF's usual port 8000 on Reolink, 80 on
 * many others), with a WS-Security UsernameToken digest login, the camera's
 * clock taken into account. No XML library: the few elements needed are
 * found by name. Used by the agent (agent.c), one camera to a thread. */
#ifndef ONVIF_H
#define ONVIF_H

#include <stddef.h>

typedef struct onvif_cam onvif_cam;

struct onvif_event {
    char kind[24];   /* the short name: visitor, people, vehicle, animal, face, package, motion, or the topic's last part */
    int on;          /* its state became true (1) or false (0) */
};

onvif_cam *onvif_new(const char *url);
void onvif_free(onvif_cam *c);
/* Its clock, its event service, and a subscription. 0, or -1 with a few words in err. */
int onvif_subscribe(onvif_cam *c, char *err, size_t errn);
/* Wait up to timeout_s for events; those that changed (not the first report of each state) in
 * ev. How many, or -1 with err: then subscribe again. Renews the subscription when it is due. */
int onvif_pull(onvif_cam *c, int timeout_s, struct onvif_event *ev, int max, char *err, size_t errn);
/* Take the subscription back (quickly; the camera has room for only a couple). */
void onvif_unsubscribe(onvif_cam *c);
/* From another thread: wake a pull or subscribe waiting on the network, which then fails. */
void onvif_abort(onvif_cam *c);
/* host:port, for the log: never the password */
const char *onvif_where(const onvif_cam *c);

/* What a camera is and has, for discovery (discover.c). */
struct onvif_media {
    char maker[48], model[64];
    char stream[320];       /* rtsp://, the H.264 profile for the whole screen: the smallest at least 320 wide */
    char snapshot[320];     /* GetSnapshotUri for that profile, as the camera gave it */
    int width, height;      /* that profile's picture */
    int events;             /* it has an event service */
};
/* Does ONVIF answer at this address? Its clock, asked without a login. 0, or -1 with err. */
int onvif_hello(onvif_cam *c, char *err, size_t errn);
/* Who made it, and its stream and snapshot, asked with its login. 0, or -1 with err. */
int onvif_media(onvif_cam *c, struct onvif_media *m, char *err, size_t errn);

/* for the tests (tests/test_onvif.c) */
int onvif_parse_profiles(const char *xml, char *token, size_t tn, int *w, int *h);
int onvif_parse_events(const char *xml, struct onvif_event *ev, int max);
void onvif_kind(const char *topic, char *out, size_t n);
long long onvif_parse_time(const char *xml);   /* GetSystemDateAndTime's UTC as seconds since 1970, or -1 */
void onvif_digest(const unsigned char *nonce, size_t nn, const char *created, const char *password, char out[29]);
void onvif_sha1(const unsigned char *data, size_t n, unsigned char out[20]);

#endif
