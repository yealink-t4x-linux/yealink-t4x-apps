// SPDX-License-Identifier: AGPL-3.0-or-later
/* discover: from a camera's address and login to everything CCTV needs, written
 * to found.json (camcfg.h). WS-Discovery lists the cameras on the network; for
 * each camera in cameras.json, ONVIF gives its make, its stream and its
 * snapshot, and the snapshot is tried before it is kept:
 *
 * - The ONVIF address: the one the camera gave WS-Discovery, else the
 *   address's own port, else ports 8000 (Reolink), 80 and 2020 (Tapo) in turn.
 * - The stream: the H.264 profile at least 320 wide and smallest (a sub
 *   stream), as the phone decodes about 640 x 480 at its best.
 * - The picture: a Reolink's GetSnapshotUri is plain http://, which the camera
 *   sends on to its web page, and is full size whatever the profile. Its own
 *   cgi-bin Snap, over https and at the stream's size, is used in its place,
 *   with the login in the query, as Snap wants it. Any other camera's is used
 *   as it gave it, then over https if that fails.
 *
 * Used by the agent, which keeps found.json up to date, and by the app, which
 * fills in what is missing when the agent is not let run. */
#ifndef DISCOVER_H
#define DISCOVER_H

#include "camcfg.h"

/* What found.json needs now, worked out and written: WS-Discovery when scan is set; each camera
 * not found yet, those that failed too with retry, and every one when the page asked to look
 * again (cameras.json's scan is not found.json's). 1 if found.json changed, 0 if not. *stop,
 * set from another thread, ends it early. */
int discover_run(const char *dir, struct camcfg_all *all, int scan, int retry, volatile int *stop);

/* who says what discovery does, in the log: the program's name */
extern const char *discover_who;

/* Would discover_run do anything (without scan)? */
int discover_needed(const struct camcfg_all *all, int retry);

#endif
