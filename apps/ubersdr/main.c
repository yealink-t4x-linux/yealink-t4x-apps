// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * main.c: start the shell's app up, pump the UI, and leave cleanly.
 */
#include <stdio.h>
#include <stdlib.h>
#include "app.h"
#include "ui.h"

int main(void)
{
    static uber_ui u;   /* a megabyte or so: not on the stack */
    t48_event ev;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (t48_app_init() < 0) return 1;
    if (ui_init(&u) < 0) return 1;
    ui_draw(&u);

    for (;;) {
        if (t48_poll(&ev, -1) < 0) break;
        ui_event(&u, &ev);
        if (ev.type == T48_EV_QUIT) break;
        if (ui_due(&u)) ui_draw(&u);
    }
    ui_close(&u);
    return 0;
}
