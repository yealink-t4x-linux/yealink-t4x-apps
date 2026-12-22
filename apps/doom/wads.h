/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * wads: the Doom WAD files this phone can play. The one that comes with the
 * app is packed (freedoom1.wad.gz) and is unpacked on first play into a
 * temporary folder; any other WAD is read where it lies: the app's data
 * folder, or a USB stick.
 */
#ifndef DOOM_WADS_H
#define DOOM_WADS_H

#include <stddef.h>

enum { WAD_APP, WAD_DATA, WAD_USB };

typedef struct doom_wad {
    char path[320];      /* where it is now; empty for a packed WAD not yet unpacked */
    char name[64];       /* what the list calls it */
    char note[48];       /* where it came from, and what kind of game it is */
    int src;             /* WAD_APP, WAD_DATA or WAD_USB */
    int packed;          /* 1: path names a .gz holding the WAD */
    long long size;      /* bytes of the WAD, packed or not */
} doom_wad;

/* Look for WADs. Returns how many, up to max. */
int wads_scan(doom_wad *list, int max);

const char *wads_src_name(int src);

/* 1 if path is a Doom IWAD this engine can start: a WAD with E1M1 or MAP01. */
int wad_is_iwad(const char *path);

/* Called now and then while a packed WAD is unpacked: permille done. */
typedef void (*wad_progress)(int permille, void *ctx);

/* A path the engine can read: the WAD itself, or the unpacked copy of it.
 * Returns 0, or -1 with a reason in err. */
int wad_open(const doom_wad *w, char *out, size_t n, wad_progress cb, void *ctx,
             char *err, size_t errn);

#endif
