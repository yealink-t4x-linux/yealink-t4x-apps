// SPDX-License-Identifier: AGPL-3.0-or-later
/* camcfg: the cameras, as the owner set them and as CCTV found them. Two
 * files in the app's folder ($T48_APP_DATA), each with one writer:
 *
 *   cameras.json  the owner's, written by CCTV's page on the web setup page
 *                 (web/): each camera's address, login, name, whether it is in
 *                 the tiles, what it alerts on, and any address the owner put
 *                 in place of one CCTV found.
 *   found.json    CCTV's (discover.c): the ONVIF cameras that answered
 *                 WS-Discovery, and for each camera in cameras.json what its
 *                 ONVIF service gave: the picture and stream addresses and its
 *                 events. Never a password.
 *
 * camcfg_load reads both into one list: the owner's address where they gave
 * one, else the one found. Used by the app, the agent and discovery. */
#ifndef CAMCFG_H
#define CAMCFG_H

#include <stddef.h>

#define CAM_MAX 8       /* cameras in cameras.json */
#define CAM_TILES 4     /* of them in the tiles */
#define FOUND_MAX 16    /* cameras that answered WS-Discovery */

struct camcfg {
    int num;                    /* its place in cameras.json, 1 to CAM_MAX: an alert's action names it */
    /* the owner's */
    char name[64];              /* "" for the name found, or "Camera N" */
    char address[128];          /* a host, host:port, or the ONVIF address; "" when they gave the URLs themselves */
    char user[64], pass[64];
    int tiles;                  /* shown in the tiles */
    char alerts[128];           /* the kinds it alerts on, comma separated: visitor, people, vehicle, animal, motion */
    char urgent[128];           /* of those, the ones that open CCTV by themselves */
    char my_picture[320], my_stream[320], my_onvif[256];   /* the owner's own, in place of the ones found; "" for none */
    /* found (found.json), for this address and user */
    int found;                  /* 1 found, -1 tried and failed (why in error), 0 not tried yet */
    char error[96];
    char found_name[64], maker[48], model[64];
    char f_picture[320], f_stream[320], f_onvif[256];
    int picture_query;          /* the picture's login goes in its query (Reolink's Snap), not as an HTTP login */
    /* what is used: the owner's, else found */
    char shown_name[64];
    char picture[320], stream[320], onvif[256];   /* without the login: see camcfg_with_login */
};

struct found_cam {
    char host[64];
    char onvif[192];            /* its ONVIF device address, as it answered */
    char name[64], model[64];
};

struct camcfg_all {
    struct camcfg cam[CAM_MAX];
    int n;
    int scan;                   /* cameras.json's "scan": the page's Look again counts it up */
    int found_scan;             /* found.json's: the scan it last answered */
    struct found_cam found[FOUND_MAX];
    int nfound;
    long long scanned;          /* when WS-Discovery last ran (seconds since 1970), 0 never */
};

/* Both files from dir (NULL: $T48_APP_DATA, else "."). 0; -1 only if cameras.json is
 * there and is not a list of cameras (no cameras, then). */
int camcfg_load(const char *dir, struct camcfg_all *all);

/* An address with the camera's login in it: user:password@ after the scheme, escaped, unless it
 * has one; for a picture whose login goes in the query, &user=..&password=.. on the end. */
void camcfg_with_login(const struct camcfg *c, const char *url, int query, char *out, size_t n);

/* found.json written whole and renamed into place. */
int camcfg_save_found(const char *dir, const struct camcfg_all *all);

/* The file's path in dir (NULL: $T48_APP_DATA). */
void camcfg_path(const char *dir, const char *name, char *out, size_t n);

/* JSON string escaping, for found.json and the tests. */
void camcfg_json_str(char *out, size_t n, const char *s);

#endif
