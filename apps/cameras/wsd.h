// SPDX-License-Identifier: AGPL-3.0-or-later
/* wsd: finding ONVIF cameras with WS-Discovery (ONVIF Core, 7.3). One Probe
 * for a NetworkVideoTransmitter to 239.255.255.250:3702, and every camera on
 * the network answers with its ONVIF address, its name and its model. Only
 * cameras: a recorder (an NVR) answers too, and is left out. */
#ifndef WSD_H
#define WSD_H

#include "camcfg.h"

/* Ask, and listen for ms. How many answered (no more than max, one each), or -1 if the
 * phone could not ask. $CCTV_WSD_TO (host:port) asks there instead: the tests' stand-in. */
int wsd_probe(int ms, struct found_cam *out, int max);

/* for the tests: one answer, as a camera sends it. 0, or -1 if it is not a camera's. */
int wsd_parse(const char *xml, struct found_cam *out);

#endif
