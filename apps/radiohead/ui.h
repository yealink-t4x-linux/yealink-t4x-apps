// SPDX-License-Identifier: AGPL-3.0-or-later
/* ui: the RadioHead app's front end. It draws what the radio service describes
 * and passes keys and touches on as requests; it keeps no radio state of its
 * own beyond the call list. Laid out for the T48S (800x480, touch) and the
 * T46S (480x272, four soft keys). */
#ifndef RADIO_UI_H
#define RADIO_UI_H
#include "t48.h"

#define UI_FD_SVC 1                /* t48_watch_fd ids */
#define UI_FD_HOST 2

void ui_start(int svc_fd, const char *data_dir);
/* an event from the shell; 1: leave the app */
int ui_event(const t48_event *ev);
void ui_stop(void);
/* the service moved the sound (from radio.c) */
void ui_route_changed(const char *route);

/* radio.c: the session around PAUSE and RESUME */
void host_pause(void);
void host_resume(void);
#endif
