/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * sound: Doom's sound effects on the phone's loudspeaker. The WAD's effects
 * are 8-bit unsigned mono at whatever rate the lump says, nearly always
 * 11025; the phone plays 16000 signed 16-bit. Each effect is turned into the
 * phone's format the first time it is played and mixed here.
 *
 * Doom's music is not played: that needs an OPL synthesiser, and the sounds
 * are the part that matters in play.
 */
#ifndef DOOM_SOUND_H
#define DOOM_SOUND_H

/* Keep the ring about this full: 40 ms, so a late frame leaves no gap. */
void sound_feed(void);

#endif
