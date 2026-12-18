/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * sdr: the services, and the calls that reach whichever a session is with.
 * A new service is one more sdr_service in the table below: its start,
 * stop, tune, zoom, pan and mute, filling an sdr_spectrum and an sdr_sink
 * as ubersdr.c does. Nothing else in an app changes.
 */
#include <stdio.h>
#include <string.h>
#include "sdr.h"

static const sdr_service *const services[] = {
    &sdr_ubersdr,
};

const sdr_service *sdr_service_find(const char *id)
{
    for (size_t i = 0; id && i < sizeof services / sizeof *services; i++)
        if (!strcmp(services[i]->id, id)) return services[i];
    return NULL;
}

const sdr_service *sdr_service_at(int i)
{
    if (i < 0 || (size_t)i >= sizeof services / sizeof *services) return NULL;
    return services[i];
}

static const sdr_service *svc_of(sdr_session *s) { return s ? ((struct sdr_session_head *)s)->svc : NULL; }

sdr_session *sdr_start(const sdr_service *svc, const sdr_address *a, const char *password, const sdr_params *p,
                       sdr_spectrum *sp, const sdr_sink *sink, sdr_state *st)
{
    return svc ? svc->start(a, password, p, sp, sink, st) : NULL;
}

void sdr_stop(sdr_session *s) { if (s) svc_of(s)->stop(s); }
int sdr_tune(sdr_session *s, long long f, const char *mode, int low, int high) { return s ? svc_of(s)->tune(s, f, mode, low, high) : -1; }
int sdr_zoom(sdr_session *s, long long center, double bin_hz) { return s ? svc_of(s)->zoom(s, center, bin_hz) : -1; }
int sdr_pan(sdr_session *s, long long center) { return s ? svc_of(s)->pan(s, center) : -1; }
int sdr_mute(sdr_session *s, int muted) { return s ? svc_of(s)->mute(s, muted) : -1; }

void sdr_send(sdr_session *s, const sdr_tuner *t, int what)
{
    if (!s) return;
    if (what & SDR_SEND_TUNE) sdr_tune(s, t->freq, t->mode, t->bwlow, t->bwhigh);
    if (what & SDR_SEND_ZOOM) sdr_zoom(s, t->center, t->bin_hz);
    if (what & SDR_SEND_PAN) sdr_pan(s, t->center);
}

void sdr_params_from(sdr_params *p, const sdr_tuner *t)
{
    memset(p, 0, sizeof *p);
    p->frequency = t->freq;
    snprintf(p->mode, sizeof p->mode, "%s", t->mode);
    p->bw_low = t->bwlow;
    p->bw_high = t->bwhigh;
    p->center = t->center;
    p->bin_hz = (double)sdr_source_span(t->span) / 1024.0;
}

int sdr_state_init(sdr_state *st)
{
    memset(st, 0, sizeof *st);
    return pthread_mutex_init(&st->lock, NULL) ? -1 : 0;
}

void sdr_state_set(sdr_state *st, int connecting, int connected, int refused, int audio_ok, int spec_ok,
                   const char *status, const char *error)
{
    pthread_mutex_lock(&st->lock);
    if (connecting >= 0) st->connecting = connecting;
    if (connected >= 0) st->connected = connected;
    if (refused >= 0) st->refused = refused;
    if (audio_ok >= 0) st->audio_ok = audio_ok;
    if (spec_ok >= 0) st->spec_ok = spec_ok;
    if (status) snprintf(st->status, sizeof st->status, "%s", status);
    if (error) snprintf(st->error, sizeof st->error, "%s", error);
    pthread_mutex_unlock(&st->lock);
}
