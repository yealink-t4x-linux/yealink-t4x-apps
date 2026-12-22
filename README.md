# yealink-t4x-apps

Apps for the open firmware for the Yealink SIP-T48S desk phone: [yealink-t4x-linux/yealink-t4x-linux](https://github.com/yealink-t4x-linux/yealink-t4x-linux). How apps fit in: [docs/architecture.md](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/docs/architecture.md#3-apps) in the firmware repo.

| App | Category | What it does |
|---|---|---|
| [hello](apps/hello) | General | The smallest useful app. Copy it to start your own. |
| [waterfall](apps/waterfall) | Radio | Live receive waterfall and recent frames of a pdn-soundmodem station (GB7RDG unless you change its address). Tap a frame for its details. |
| [links](apps/links) | Radio | A LinBPQ packet node at a glance: open links, sessions and neighbours (GB7RDG unless you change its address). |
| [UberSDR](apps/ubersdr) | Radio | Listen to public UberSDR receivers or your own: a 0-30 MHz waterfall, USB, LSB, CW and AM, filters and bands. |
| [RadioHead](apps/radiohead) | Radio | A radio control head: DMR, YSF and D-STAR over IP with a DVstick or an AMBEserver, M17, EchoLink, AllStarLink, an SDR receiver, and a RadioFoundry radio on its cable. Mute is PTT. |
| [Codec2](apps/radiohead.codec2) | Radio | Codec2 in software, a module of RadioHead: M17's voice. |
| [Serial loopback](apps/loopback) | Tools | Checks a USB serial adapter with TX joined to RX: sends the keys pressed and shows what comes back. |
| [snake](apps/snake) | Games | The classic game: eat apples, grow, get faster. Keys or touch. |
| [nes](apps/nes) | Games | Plays NES games, with sound. Two free ones come with it; more load from the data folder or a USB stick. |
| [doom](apps/doom) | Games | Doom and Freedoom, with sound effects. Freedoom Phase 1 comes with it; other WADs load from the data folder or a USB stick. |
| [demo](apps/demo) | Media | Real-time 3D, a tunnel, plasma and a scroller, in the old demo style, with a chiptune made as it plays: what the phone can draw and play. |
| [CCTV](apps/cameras) | Media | Up to four network cameras: their JPEG pictures in tiles, and one camera's H.264 stream (RTSP) on the whole screen. |

![waterfall](apps/waterfall/screenshots/live.png)
![links](apps/links/screenshots/live.png)
![UberSDR](apps/ubersdr/screenshots/waterfall.png)
![RadioHead](apps/radiohead/screenshots/main.png)
![Serial loopback](apps/loopback/screenshots/loop.png)
![snake](apps/snake/screenshots/playing.png)
![nes](apps/nes/screenshots/game.png)
![doom](apps/doom/screenshots/game.png)
![demo](apps/demo/screenshots/knot.png)
![CCTV](apps/cameras/screenshots/tiles.png)

## The feed

Every push to `main` builds the apps and publishes them at **https://yealink-t4x-linux.github.io/yealink-t4x-apps/main/**: `index.json` there is the phone's default app feed, with a `.t48app` package for each app beside it and a page for people. The same feed is also published at the top, https://yealink-t4x-linux.github.io/yealink-t4x-apps/index.json, the default address of firmware before the move to `main/`, and stays there for phones not yet updated. The format is in the SDK's README ([sdk/README.md](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/sdk/README.md#packages-and-feeds) in the firmware repo).

## The Testing channel

New versions of apps go to the `testing` branch first. Every push to it publishes a second feed, **https://yealink-t4x-linux.github.io/yealink-t4x-apps/testing/index.json**, which nobody gets unless they add it on the phone under Settings, Apps, Feeds. Adding it is the opt in. A push to either branch publishes both feeds, stable from `main` and Testing from `testing` ([tools/channels.sh](tools/channels.sh)).

- **To test an app:** a pull request into `testing`, with the app's `version` in `manifest.json` raised. Without a higher version the phone offers nothing new.
- **Versions are numbers only**, as `1.3.0.1` or `1.2.90`: no `-beta` or `-rc`. The phone compares versions number by number and puts any suffix above the plain release, so `1.3.0-beta.1` would rank above `1.3.0`, and testers would never be offered the release.
- **An app installed from the Testing feed** takes its updates from that feed only, and one installed from the stable feed from the stable feed only ([docs/apps.md](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/docs/apps.md#feeds) in the firmware repo). To try the testing version of an app already on the phone, remove it and install it again from the Testing feed; to go back, the same from the stable feed.
- **To promote an app**, copy its folder from `testing` to `main` whole, in a pull request into `main`:

  ```
  git switch -c promote-myapp origin/main
  git restore --source=origin/testing --staged --worktree apps/myapp
  git commit -m "myapp: 1.3.0 to stable"
  ```

  `git restore` takes files deleted on `testing` away too, which `git checkout testing -- apps/myapp` would not.
- **Each feed is built with its own SDK.** Stable, from `main`, with the firmware's `sdk-latest`. Testing, from `testing` and pull requests into it, with the SDK on the firmware's `system-latest`: the build its testing channel serves, from the newest commit to its `main`. So an app in testing can use an [API level](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/docs/app-protocol.md) as soon as testing phones have it. An app that needs a level `sdk-latest` does not have yet stays in testing until it does: on `main` it would not build.
- **Everything outside `apps/`** (the `Makefile`, `tools/`, CI) is changed on `main`, so both feeds are built the same way.
- **`main` is merged into `testing`** after each promotion and each change outside `apps/`. The promoted folder is already the same on both, so the merge is clean.
- A new app may start in `testing` and come to `main` when it is ready.

## Writing an app

An app is a folder: a `manifest.json`, a 96 x 96 icon (`icon.ppm`, binary PPM) and one static ARM program that talks to the phone's shell over a socket. The shell gives it a screen buffer to draw in, and sends it keys, touches, its settings, and "you are paused" when the owner goes Home or a call comes in. [docs/app-protocol.md](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/docs/app-protocol.md) is the full contract, including the manifest.

**1. Get the SDK** (x86-64 Linux; needs `make`, a C compiler and python3):

```
curl -fsSLO https://github.com/yealink-t4x-linux/yealink-t4x-linux/releases/download/sdk-latest/t48s-sdk.tar.gz
tar -xzf t48s-sdk.tar.gz && t48s-sdk/relocate-sdk.sh
export T48_SDK=$PWD/t48s-sdk
```

**2. Copy hello.** `cp -r apps/hello apps/myapp`, then in the copy rename `hello.c`, set `APP` and `SRC` in the `Makefile`, and give `manifest.json` your app's `id` (the same as `APP`), `name`, `version`, `description`, `category` and settings. The category is one of General, Games, Radio, Tools and Media: the phone's app store and the feed page group apps by it, and an app without one is General. The `id` is a-z, 0-9, `-`, `.` and `_`. A `website` is optional: an `http://` or `https://` address for the app's own page, its source or its manual, which the feed page links to under the description (the phone does not show it).

**3. Write it** with libt48. `$T48_SDK/share/t48/libt48/include/t48.h` lists everything: drawing, fonts, a JSON reader, a WebSocket client, timers, watching your own sockets, settings. [hello.c](apps/hello/hello.c) shows the shape of an app: start, draw, then a loop over events. Take colours from `t48_theme_now()` (ground, ink, quiet ink, go, stop) and draw everything again on `T48_EV_THEME`, and the app wears whichever theme the owner picked in Settings, Screen, Theme; the fonts follow by themselves, and `t48_ui_*` draws the shell's own header, buttons and rows. Answer PAUSE by closing network connections (the app is frozen a second later) and RESUME by drawing everything again. A short press of X is "back"; leave with `return 0` when there is nowhere to go back to.

**4. Build and try it on this PC:**

```
cd apps/myapp
make            # build/arm/myapp for the phone, build/host/myapp for the simulator
make shot       # start it in the simulator, picture in build/shot.png
make check      # run tests/*.script in the simulator
```

The simulator is the real shell with the screen kept in memory; a script presses keys, touches the screen and takes pictures (commands in [docs/shell.md](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/docs/shell.md#the-simulator)). `tests/APP.conf` holds `key=value` settings for the tests. Put the pictures you want people to see in `screenshots/`.

**5. Put it on a phone** running the firmware, over SSH:

```
make package    # build/myapp-0.1.0.t48app
ssh root@PHONE 'cat > /tmp/app.t48app && t48-app install /tmp/app.t48app' < build/myapp-0.1.0.t48app
```

It appears in the launcher. Settings go in `/data/config/apps/myapp.conf` as `key=value` lines until the phone has settings screens.

**6. Get it into the feed:** a pull request adding `apps/myapp`. CI builds every app, runs its simulator tests and, once merged, publishes it. What a pull request needs: [CONTRIBUTING.md](CONTRIBUTING.md).

**Other languages:** anything that becomes one static ARMv6 Linux program (soft-float, no shared libraries) and speaks the protocol is an app. The protocol is a few little-endian messages on a socket and a shared memory buffer. The SDK's cross compiler and musl are there for C; Rust (`arm-unknown-linux-musleabi`), Zig or Go (`GOARCH=arm GOARM=6`) can target the phone directly. `$T48_SDK/bin/t48-pack FOLDER OUTDIR` packages any app folder.

## Icons

`tools/make-icons.py` draws the apps' icons (needs python3-pil and the DejaVu fonts). Any 96 x 96 binary PPM will do.

## Licence

AGPL-3.0-or-later (see `LICENSE`). libt48, which every app links, is AGPL-3.0-or-later too, so apps built with it are as well.

What a published package contains besides this repository's code, all linked into the one program: libt48 with glyphs of its fonts (B612, IBM Plex and Figtree, SIL Open Font Licence 1.1), musl (MIT) and GCC's runtime library (GPL-3.0-or-later with the GCC Runtime Library Exception). The icons are drawn with DejaVu fonts (Bitstream Vera licence). The nes package also carries two homebrew games by Damian Yerrick, Thwaite and Concentration Room, each GPL-3.0-or-later and shipped unchanged as separate works, with their source kept beside them: [apps/nes/roms](apps/nes/roms/README.md). The cameras package also links TJpgDec by ChaN, the JPEG decoder (its own licence, kept in its source: [apps/cameras/tjpgd](apps/cameras/tjpgd/tjpgd.c)), the SDK's mbedTLS (Apache-2.0) and FFmpeg's H.264 decoder (LGPL-2.1-or-later, its licence in the package). The doom package carries the doomgeneric port of the Doom source (GPL-2.0-or-later; source in [apps/doom/engine](apps/doom/engine)) and Freedoom Phase 1 (BSD-3-Clause, shipped unchanged as a separate work, with its licence and credits; packed as `freedoom1.wad.gz`). The ubersdr package links libopus (BSD-3-Clause) and zlib (the zlib licence); the receivers and the directory are not shipped, they are fetched at run time. Licence texts, and the source for the SDK's compiler: [NOTICE.md](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/NOTICE.md) in the firmware repo.

## Notice

Not affiliated with or endorsed by Yealink. Yealink is a trademark of its owner. Use at your own risk.
