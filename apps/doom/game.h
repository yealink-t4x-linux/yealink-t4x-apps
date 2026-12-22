/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * game: hand the screen to Doom. Doom's own loop never returns: quitting
 * from its menu ends the program, as other games here do.
 */
#ifndef DOOM_GAME_H
#define DOOM_GAME_H

int game_run(const char *wad);

#endif
