/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * sdr: listening to a software-defined receiver on the network, for any app.
 * Taken out of the UberSDR app so that the RadioHead app, and anything else, can
 * use the same code and so behave the same way:
 *
 *   - the spectrum store: rows of levels, each with the view it was taken
 *     in, kept for 100 seconds (spectrum.c);
 *   - the waterfall: draws the store for a view, keeping rendered rows so a
 *     new row costs one row of work, rescaling old rows on a zoom or pan, the
 *     colours following each row's noise floor, with the passband and the
 *     tuning marker over it and a frequency scale (waterfall.c);
 *   - the tuner: frequency, demodulator, filter, step, band and view, and the
 *     rules that move them together (tune.c, with the band, mode and step
 *     tables);
 *   - SDR services, each behind the same few calls (sdr.c): UberSDR so far
 *     (ubersdr.c, ubersdr_spectrum.c, over http.c and ws.c). A service is
 *     handed a store to fill and a sink for its sound and signal level, runs
 *     on a thread of its own, and takes tune, zoom, pan and mute commands
 *     without blocking the caller. Another service is another sdr_service
 *     added to the table in sdr.c.
 *
 * Nothing here draws anything but the waterfall and its scale, or knows of
 * any app's screens. lib/sdr/sdr.mk adds it to an app's build.
 */
#ifndef SDR_SDR_H
#define SDR_SDR_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include "t48.h"

/* ---------- the spectrum store ---------- */

#define SDR_MAX_BINS 2048
#define SDR_ROWS 1000           /* 100 s at the receiver's 10 Hz */

typedef struct sdr_spectrum {
    pthread_mutex_t lock;
    int bins;               /* bins in the current view */
    double bin_hz;          /* Hz a bin */
    long long center_hz;    /* centre of the view */
    long long span_hz;      /* bins * bin_hz */
    int head;               /* next row to write */
    int have;               /* rows written, up to SDR_ROWS */
    int serial;             /* bumped for every new row */
    int config_ok;
    uint8_t rows[SDR_ROWS][SDR_MAX_BINS];
    long long row_center[SDR_ROWS];   /* the view each row was captured in */
    long long row_span[SDR_ROWS];
    int row_bins[SDR_ROWS];
    char error[64];
    /* the service's working row: the bins the next row will hold (a frame
     * may change only some of them). The service's alone. */
    uint8_t cur[SDR_MAX_BINS];
    int cur_valid, cur_count;
} sdr_spectrum;

/* shared: the lock works across processes, for a store in shared memory
 * (mmap of a memfd), as the RadioHead service hands one to its UI. 0, or -1. */
int sdr_spectrum_init(sdr_spectrum *s, int shared);
/* Forget the rows and the view, as a new connection does. */
void sdr_spectrum_reset(sdr_spectrum *s);

/* ---------- the waterfall ---------- */

#define SDR_WF_MAX_W 1024       /* widest waterfall, pixels */

typedef struct sdr_waterfall {
    uint32_t px[SDR_ROWS][SDR_WF_MAX_W];   /* rendered rows, no overlay */
    int serial;                     /* the spectrum serial in px; -1: none */
    int w;                          /* the width they were rendered for */
    int bins;
    long long center, span;         /* and the view */
    uint32_t lut[256];
    uint32_t db_pal[61];            /* 0 to 60 dB over the row's noise floor */
    int bin_map[SDR_WF_MAX_W];      /* screen x to spectrum bin, or -1 */
    int bm_bins, bm_w;
    long long bm_vc, bm_vs;         /* the displayed view */
    long long bm_sc, bm_ss;         /* and the receiver's wider view */
} sdr_waterfall;

void sdr_waterfall_init(sdr_waterfall *wf);
/* Make the next draw render every row again. */
static inline void sdr_waterfall_forget(sdr_waterfall *wf) { wf->serial = -1; }
/* Whether a draw of this width and view can use the rows already rendered:
 * if not, the caller should redraw its whole screen, not only the waterfall. */
int sdr_waterfall_stale(const sdr_waterfall *wf, const sdr_spectrum *sp, int w, long long vc, long long vs);
/* Renders the rows that are new and copies the picture into s at x, y, w by h
 * for the view centred on vc, vs Hz wide (0: 30 MHz). 0 when there is
 * nothing to draw yet (nothing is drawn; *configured says whether the service
 * has described its view), 1 when it drew. */
int sdr_waterfall_draw(sdr_waterfall *wf, sdr_spectrum *sp, t48_surface *s, int x, int y, int w, int h,
                       long long vc, long long vs, int *configured);
/* The passband (freq + low to freq + high), a little opaque, and the marker at freq. */
void sdr_waterfall_passband(t48_surface *s, int x, int y, int w, int h, long long vc, long long vs,
                            long long freq, int low, int high);
/* A frequency scale, h pixels high, for the view, in the current theme. */
void sdr_waterfall_scale(t48_surface *s, int x, int y, int w, int h, long long center, long long span);

/* ---------- the tuner ---------- */

typedef struct sdr_mode {
    const char *key, *label;    /* as the services say it, and as people do */
    int n, width[4], def;       /* the filters, Hz, and the one a mode starts with */
} sdr_mode;
extern const sdr_mode sdr_modes[];
extern const int sdr_mode_count;
int sdr_mode_index(const char *key);                       /* 0 if unknown */
void sdr_mode_edges(int mi, int filter, int *low, int *high);
int sdr_filter_for_width(int mi, int width);
void sdr_fmt_width(char *out, size_t n, int width);        /* 2.7k, 500 */

extern const int sdr_steps[];
extern const char *const sdr_step_labels[];
extern const int sdr_step_count;
#define SDR_STEP_DEFAULT 0
#define SDR_STEP_MW 4
#define SDR_STEP_SW 3

typedef struct sdr_band {
    const char *name;
    long long low, high;    /* Hz */
    long long frequency;    /* where a tap tunes */
    const char *mode;
    int bw_low, bw_high;
    long long span;         /* spectrum span, Hz */
} sdr_band;
extern const sdr_band sdr_bands[];
extern const int sdr_band_count;

#define SDR_TOP_HZ 30000000LL

void sdr_fmt_freq(char *out, size_t n, long long hz);    /* 7.074.000 */
void sdr_fmt_mhz(char *out, size_t n, long long hz);     /* 7.074 */
long long sdr_clamp_hz(long long hz);
/* What to ask the receiver for: more than the view, so a pan or a zoom step
 * out still has data at the edges. */
long long sdr_source_span(long long view);
long long sdr_nice_step(long long span, int width);

/* Where the receiver is tuned and what it shows. */
typedef struct sdr_tuner {
    long long freq;
    char mode[8];           /* usb, lsb, cwu, cwl, am */
    int bwlow, bwhigh;      /* filter edges, Hz from freq */
    int filter;             /* which of the mode's filters */
    int step;               /* index into sdr_steps */
    int band;               /* index into sdr_bands, or -1: free tuning */
    long long center;       /* the view */
    long long span;
    double bin_hz;          /* asked of the receiver: its span over 1024 bins */
} sdr_tuner;

/* What a change needs sent to the receiver, in this order. */
enum { SDR_SEND_TUNE = 1, SDR_SEND_ZOOM = 2, SDR_SEND_PAN = 4 };

void sdr_tuner_init(sdr_tuner *t);     /* 40 m FT8, USB 2.7k, 200 kHz around it */
int sdr_tune_to(sdr_tuner *t, long long f);
int sdr_tune_by(sdr_tuner *t, long long d);
int sdr_set_mode(sdr_tuner *t, int mi);
int sdr_cycle_mode(sdr_tuner *t);
int sdr_cycle_filter(sdr_tuner *t);
int sdr_set_filter(sdr_tuner *t, int filter);
int sdr_set_band(sdr_tuner *t, int i);
int sdr_cycle_band(sdr_tuner *t);
int sdr_zoom_set(sdr_tuner *t, long long span);
int sdr_zoom_by(sdr_tuner *t, double factor);
int sdr_zoom_cycle(sdr_tuner *t);
/* a drag of dx pixels across a waterfall width wide, from start_center */
int sdr_pan_px(sdr_tuner *t, int dx, int width, long long start_center);
/* a frequency typed in: tuned, in the middle of a view that can resolve it */
int sdr_go_to(sdr_tuner *t, long long f);

/* ---------- services ---------- */

/* Where a receiver is: its address (http:// or https://), or a host and port. */
typedef struct sdr_address {
    char url[240];
    char host[128];
    int port;
    int tls;
} sdr_address;

/* What a service is told at the start, and keeps up to date. */
typedef struct sdr_params {
    long long frequency;    /* the tuned frequency */
    char mode[8];           /* usb, lsb, cwu, cwl, am */
    int bw_low, bw_high;    /* filter edges, Hz */
    long long center;       /* spectrum centre */
    double bin_hz;          /* 0: the server's full span */
} sdr_params;

/* How it is going, under its lock: for a screen to read. */
typedef struct sdr_state {
    pthread_mutex_t lock;
    int connecting;
    int connected;
    int refused;
    int audio_ok;
    int spec_ok;
    char status[192];
    char error[128];
} sdr_state;
int sdr_state_init(sdr_state *st);
/* Each argument: -1 to leave it, else the new value; a text NULL leaves it. */
void sdr_state_set(sdr_state *st, int connecting, int connected, int refused, int audio_ok, int spec_ok,
                   const char *status, const char *error);

/* Where the sound goes: called on the service's thread. */
typedef struct sdr_sink {
    void *ctx;
    int rate;               /* samples a second wanted: 8000, 12000, 16000, 24000 or 48000 */
    void (*pcm)(void *ctx, const int16_t *pcm, int n);
    /* the signal and noise in dBFS, as the receiver measures them; have 0: no reading */
    void (*level)(void *ctx, int have, float power_db, float noise_db);
} sdr_sink;

typedef struct sdr_session sdr_session;
typedef struct uber_list uber_list;     /* a receiver list: below */

typedef struct sdr_service {
    const char *id;         /* as a code plug or setting names it: "ubersdr" */
    const char *label;      /* "UberSDR" */
    sdr_session *(*start)(const sdr_address *a, const char *password, const sdr_params *p,
                          sdr_spectrum *sp, const sdr_sink *sink, sdr_state *st);
    void (*stop)(sdr_session *s);
    int (*tune)(sdr_session *s, long long frequency, const char *mode, int low, int high);
    int (*zoom)(sdr_session *s, long long center, double bin_hz);
    int (*pan)(sdr_session *s, long long center);
    int (*mute)(sdr_session *s, int muted);
    /* its public receiver list, if it has one: the default address, and the
     * call that fetches it (blocking: call it on a thread) */
    const char *list_url;
    int (*list)(const char *url, const char *cache, uber_list *out);
} sdr_service;

/* Every session begins with this, so the calls below find their service. */
struct sdr_session_head { const sdr_service *svc; };

extern const sdr_service sdr_ubersdr;
const sdr_service *sdr_service_find(const char *id);      /* NULL if none */
const sdr_service *sdr_service_at(int i);                 /* NULL past the last */

/* Start a session with a service: its own thread. NULL if it could not start. */
sdr_session *sdr_start(const sdr_service *svc, const sdr_address *a, const char *password, const sdr_params *p,
                       sdr_spectrum *sp, const sdr_sink *sink, sdr_state *st);
void sdr_stop(sdr_session *s);
int sdr_tune(sdr_session *s, long long frequency, const char *mode, int low, int high);
int sdr_zoom(sdr_session *s, long long center, double bin_hz);
int sdr_pan(sdr_session *s, long long center);
int sdr_mute(sdr_session *s, int muted);
/* What a tuner change needs, sent (SDR_SEND_*). */
void sdr_send(sdr_session *s, const sdr_tuner *t, int what);
/* A session's starting parameters, from a tuner. */
void sdr_params_from(sdr_params *p, const sdr_tuner *t);

/* ---------- receiver lists ---------- */

/* A receiver a service's directory lists, and the list, as the UberSDR app
 * has always kept them (the type names are its). */
#define UBER_MAX_INSTANCES 160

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

struct uber_list {
    pthread_mutex_t lock;
    uber_instance items[UBER_MAX_INSTANCES];
    int n;
    int loading;
    int done;
    char error[128];
};

/* UberSDR's: the directory's answer, cached for an hour at cache (NULL: not
 * cached), parsed into list sorted by distance. 0, or -1 with list->error. */
int instances_fetch(const char *directory, const char *cache, uber_list *list);
int instances_parse(const char *json, size_t len, uber_list *list);
/* The receiver at url as the list's first row, "My receiver". */
void instances_mine(uber_list *list, const char *url);

/* ---------- HTTP and WebSocket, for services and apps ---------- */

/* 0 and a body on success, -1 with a reason. Free the body with http_free. */
int http_get(const char *url, char **body, size_t *len, char *err, size_t errn);
int http_post_json(const char *url, const char *json, char **body, size_t *len, char *err, size_t errn);
int http_post_json_status(const char *url, const char *json, int *status,
                          char **body, size_t *len, char *err, size_t errn);
void http_free(void *body);
/* The name every request carries: UBER_UA until an app sets its own. */
void http_ua(const char *ua);
const char *http_agent(void);
#ifndef UBER_UA
#define UBER_UA "t48s-ubersdr/0.1"
#endif

typedef struct uber_ws uber_ws;
typedef void (*ws_cb)(void *ctx, int binary, const unsigned char *data, size_t len);
/* Blocks for the connection and the upgrade, up to a timeout. NULL with a reason. */
uber_ws *ws_open(const char *url, const char *ua, const char *password, char *err, size_t errn);
int ws_fd(const uber_ws *ws);
/* Reads what has arrived; 0 if nothing complete, -1 when the socket has gone. */
int ws_read(uber_ws *ws, ws_cb cb, void *ctx);
int ws_send_text(uber_ws *ws, const char *text, size_t len);
int ws_send_binary(uber_ws *ws, const void *data, size_t len);
void ws_close(uber_ws *ws);

#endif
