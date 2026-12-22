// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * game.c: starting Doom on a WAD.
 *
 * The engine keeps its configuration and its savegames in the folder it is
 * started in, so it is started in the app's data folder; the WAD is named by
 * its full path. Doom quits by calling exit(), which is how the app ends.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "doomgeneric.h"
#include "game.h"

static const char *data_dir(void)
{
    const char *d = getenv("T48_APP_DATA");
    return d && *d ? d : ".";
}

int game_run(const char *wad)
{
    char *path = realpath(wad, NULL);
    char arg0[] = "doom", arg1[] = "-iwad";
    char *argv[4];

    if (!path) path = strdup(wad);
    if (!path) return -1;
    if (chdir(data_dir()) < 0)
        fprintf(stderr, "doom: no data folder, saves will not be kept\n");

    argv[0] = arg0;
    argv[1] = arg1;
    argv[2] = path;
    argv[3] = NULL;

    doomgeneric_Create(3, argv);
    for (;;) doomgeneric_Tick();
    return 0;
}
