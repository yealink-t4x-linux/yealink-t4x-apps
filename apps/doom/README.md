# Doom

Doom on the phone: the doomgeneric port of the Doom source, with Freedoom Phase 1 in the package and other WADs loaded from the data folder or a USB stick. Sound effects only.

![the list](screenshots/list.png)
![the controls](screenshots/controls.png)
![Freedoom's title](screenshots/title.png)
![the game](screenshots/game.png)

The list takes the arrows, or a touch, and OK plays; X closes the app. Controls, the last row, opens the page of keys below, where OK or X goes back.

## Keys

| Key | |
|---|---|
| Arrows | Move forward and back, turn |
| OK | Fire; choose in Doom's menus; a second press answers yes to a question |
| * | Use: open doors, press switches |
| 0 | Strafe, held with left and right |
| 1 to 7 | Weapons |
| 8 | Run, held |
| # | Map |
| X | Doom's menu: save, load, options, quit; a question is answered no |
| Hold X | Home; the game waits |
| Volume | Loudness |

## The picture

Doom draws 320 x 200 in 256 colours. Each frame is expanded through the palette the engine has just set and every pixel is drawn twice across and twice down: 640 x 400, centred at (80, 40) in the shell's 800 x 480 buffer. A whole picture is flipped at the screen's refresh, 67.8 times a second, so a picture is never shown half drawn. Doom's game tics run 35 times a second.

On a shell without flipping (before API level 3), the same picture goes into the shared screen and a DAMAGE box has the shell copy it, which can tear.

## Speed

Measured on a T48S (ARM1176, 500 MHz), 2026-12-08, playing Freedoom:

| | |
|---|---|
| Drawing 640 x 400 into the flip buffer | 6.8 ms a frame with little on screen, 9 to 10 ms in a level |
| Frames a second | 35 to 58, depending on the scene; the game's tics stay at 35 a second |
| The app | 70 to 85% of the processor while playing |
| Unpacking Freedoom, once | 4.0 s for 28 MB, on the first play after a reboot |
| Sound | 16000 samples a second, 60 ms kept waiting; one dry gap in two minutes of play |

The 9 to 10 ms is the palette and the doubling of Doom's 320 x 200 picture; the flip itself costs nothing on this screen. Doom's renderer is the rest of the frame.

## WADs

Freedoom Phase 1 comes with the app, packed as `freedoom1.wad.gz`: the phone's `/data` has about 22 MB usable and the WAD is 27.5 MB. The first time it is played it is unpacked into a temporary folder (`TMPDIR`, normally `/tmp/t48-doom`) and used from there until the phone is rebooted. It is not kept across a reboot. [FREEDOOM.md](FREEDOOM.md) has where it came from and the checksums of the WAD and the gzip.

Other WADs are read where they lie:

- the app's data folder (`$T48_APP_DATA`, `/data/appdata/doom`) and `wads/` inside it (copy them over SSH);
- a USB stick the firmware has mounted: its top folder, `wads/` and `doom/`.

Only IWADs are listed: those with E1M1 (Doom) or MAP01 (Doom II). No id WADs come with the app. The list looks again every two seconds, so a stick shows up by itself.

## Sound

Doom's sound effects, mixed at 16000 samples a second and fed to libt48's sound ring. Music is not played: it would need an OPL synthesiser. On a shell older than API level 4, or a phone whose audio service is missing, the game is silent.

## Settings

None. The manifest asks for `audio-out` and the app uses no network.

## How it is made

The engine is doomgeneric in `engine/`: the Doom source with the platform reduced to a few functions. `dg_t48.c` is what it needs from this phone: keys, the clock and the picture. `doom.c` is the list and the Controls page; `wads.c` finds the WADs and unpacks Freedoom; `sound.c` mixes the effects; `game.c` starts the engine. Nothing in `doom.c` draws while Doom runs.

The engine keeps its configuration and savegames in the folder it is started in, so it is started in the app's data folder. Doom's menu saves and loads games there.

## Licence

The app is AGPL-3.0-or-later, as libt48 is. The engine is the doomgeneric port of the Doom source, GPL-2.0-or-later; its source is in `engine/` and its licence travels with the app as `COPYING.doomgeneric.txt`. Freedoom Phase 1 is BSD-3-Clause, shipped unchanged as a separate work; `COPYING.freedoom.txt` and `CREDITS.freedoom.txt` travel with the app, and [FREEDOOM.md](FREEDOOM.md) records the release and checksums.

Doom is a trademark of id Software. This app is not affiliated with or endorsed by id Software or Yealink.
