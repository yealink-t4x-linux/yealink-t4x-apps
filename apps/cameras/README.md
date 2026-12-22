# CCTV

Up to eight network cameras on the phone's screen, four of them as tiles, any of them one at a time on the whole screen, and alerts from them while the phone is idle: the doorbell opens CCTV on that camera by itself. Give each camera its address and login on CCTV's page on the phone's web setup page, and CCTV finds the rest over ONVIF: its picture, its stream and its alerts. In the tiles each camera is shown by fetching its JPEG picture again and again; on the whole screen it plays its H.264 stream (RTSP), and falls back to its pictures if the stream fails.

![four cameras, one refusing](screenshots/tiles.png)
![one camera's stream on the whole screen](screenshots/stream.png)
![one camera's pictures on the whole screen](screenshots/full.png)

## Cameras

The cameras are set on CCTV's page (firmware API level 14): on the phone's web setup page, Apps, CCTV, **Cameras**.

![CCTV's page on the web setup page](screenshots/page.png)

- **On the network:** the ONVIF cameras that answered WS-Discovery when CCTV last looked, by their own name, model and address. **Add** puts one in the list below, with the login of the camera before it (the cameras of a house often share one). A recorder (an NVR) answers too, and is left out. **Look again** asks again.
- **Each camera:** its name (empty: the camera's own), its address (`192.168.1.75`, or with a port, `192.168.1.75:8000`), its username and password. **Show in the tiles**: four at most; one kept out is still reached on the whole screen, after the others, and its alerts still come. **Alert** and **Open CCTV** for each kind it can report: Visitor (the doorbell pressed), a person, a vehicle, an animal, movement. Open CCTV makes that kind urgent: CCTV opens on the camera by itself. None ticked: no alerts from it, and nothing is asked of it.
- **Addresses:** what CCTV found, the picture, the stream and the ONVIF service, each in a box to change. A box changed is kept as yours and used in place of what CCTV finds; **CCTV's** puts CCTV's back. A camera without ONVIF can be given its picture and stream addresses here, with no address above; its login then goes in them, as `http://user:password@host/path`.

Save, and CCTV looks at the cameras: the page shows what it found under each, or why not (the login refused, nothing answering). It looks at once if its agent may run; otherwise when CCTV is next opened. CCTV takes changes as they are saved, open or not.

### What CCTV finds

- **The ONVIF service:** where the camera answered WS-Discovery, else at the address's port, else on 8000 (Reolink), 80 and 2020 (Tapo) in turn.
- **The stream:** of the camera's H.264 profiles, the smallest at least 320 wide: its second (sub) stream, about 640 x 480. The phone decodes H.264 in software, and a main stream of 1080p or more is too much for it.
- **The picture:** a Reolink's ONVIF snapshot address is plain `http://`, which the camera sends on to its web page, and full size whatever the profile (2560 x 1920, half a megabyte, on the doorbell). So for a Reolink CCTV uses its own `cgi-bin/api.cgi?cmd=Snap` over `https://` at the sub stream's size, with the login in the query as Snap wants it. Any other camera's snapshot address is used as it gives it, or over `https://` if that fails. Each is fetched once before it is kept.
- **The alerts:** the camera's event service.

### The files

Both are in CCTV's folder, and each can be downloaded from, or uploaded to, the Apps page (Files):

- `cameras.json`, the owner's, written by the page: `{"version": 1, "scan": 0, "cameras": [...]}`, each camera with `name`, `address`, `username`, `password`, `tiles`, `alerts` and `urgent` (lists of `visitor`, `people`, `vehicle`, `animal`, `motion`; `face` and `package` too, or the last part of another make's topic), and `picture`, `stream` and `onvif` (the owner's own; empty for CCTV's). `scan` goes up for Look again.
- `found.json`, CCTV's (it is rewritten): the cameras that answered WS-Discovery, and for each camera's address and username what was found, or the error. It never holds a password.

Passwords are kept in `cameras.json` as they are typed, readable by CCTV and by whoever can sign in to the web setup page. Over `https://` a camera's certificate is not checked: cameras on a home network make their own. The TLS itself is the firmware's (its TLS helper, `t48-tls`), so CCTV carries none of its own.

### Settings

The rest are settings (Settings, App settings, CCTV, or the web setup page's Apps page):

| Setting | Default | |
|---|---|---|
| `interval` | `1000` | one camera on the whole screen: a new picture every this many milliseconds, 100 or more. 125 asks for 8 a second |
| `interval_tiles` | `1000` | the same for each camera in the tiles, where four share the phone's processor |
| `fill` | off | fill each box, cutting the edges off the picture, rather than showing all of it with black bars |
| `deblock` | on | the H.264 deblocking filter for streams: off saves a fifth of the processor, for blockier pictures |
| `alert_still` | on | an alert's banner shows the camera's picture at that moment |
| `alert_stay` | `60` | seconds CCTV stays open after an alert opened it, if nobody touches it; 0 stays |

From 0.3.0: the cameras were settings (`cam1_url` and the like). They are not read any more: set them again on the page.

## Use

- **Tiles:** one box per camera in the tiles. Touch one, or pick it with the arrows and press OK, to have it on the whole screen. A lamp by each name: green, pictures coming; red, the last fetch failed (why is written over the picture); amber, waiting for the first, or the camera not found (why is written in its box).
- **The whole screen:** a camera with a stream address plays its stream; its tile's picture is shown bigger until the stream's first key picture comes, up to the camera's key picture interval. A touch or OK shows the camera's name, whether it is the stream or pictures (and how often they are asked), and their size, for 5 seconds. How many pictures a second came goes to the phone's log when the camera leaves the whole screen. If the stream fails it says why, shows pictures, and tries the stream again after 2 seconds, then less often, every 20 seconds at most. Previous, Tiles and Next (or left and right) move about, through every camera, those kept out of the tiles too. X goes back to the tiles, and from the tiles X closes the app.
- **On a T46S** the same with the arrows, OK and X, on its own 480 x 272 screen.

Only the cameras on the screen are fetched: on the whole screen, just the one. Each keeps its connection open between pictures, and nothing is fetched while the app is off the screen. A stream is played over TCP (RTP inside the RTSP connection), video only, and ended when its camera leaves the whole screen.

![on a T46S](screenshots/t46s-tiles.png)
![one camera on a T46S](screenshots/t46s-full.png)
![no cameras set](screenshots/none.png)

## How fast

Measured on a T48S, the whole screen, a camera over `https://` on the same network with the connection kept open:

| The camera's picture | Fetched | Decoded and fitted | On the screen |
|---|---|---|---|
| 640 x 360, 21 kB | 21 ms | 71 ms | 7.8 a second with `interval` 125 |
| 1920 x 1080, 82 kB (from a file) | | about 600 ms | 1.6 a second |

And a Reolink doorbell's sub stream, H.264 High, 640 x 480 at 7 a second, a key picture every 4 seconds: all 7 a second, decoding and fitting each in 91 ms on average (230 ms for a key picture), 64% of the processor; 79 ms and 56% without deblocking. The first picture comes when the next key picture does, so a shorter key picture interval on the camera opens a stream sooner.

The phone's processor decodes the pictures, and a big one takes time: four tiles of large pictures fill it. Ask the camera for a small picture where it can make one: some take a size in the address (Reolink's API lists `width` and `height` for `cmd=Snap`), and a camera's second (sub) stream often has its own snapshot address. A camera that closes the connection after each picture costs about 100 ms more for each, for the new TLS handshake.

`make bench` builds `build/arm/cameras-bench`. Copy it to the phone and run `cameras-bench URL [COUNT]` there over SSH to time one camera: each fetch and decode, and the rate one after another. With an `rtsp://` address it times the stream, and `cameras-bench URL COUNT 800 480 nodeblock` without deblocking.

## Alerts

CCTV has an agent (firmware with app API 12): a small second program, `cameras-agent`, that the phone runs in the background once the owner lets it (Settings, App settings, CCTV, Run in the background). It keeps `found.json` up to date: it looks at the cameras when it starts, when `cameras.json` changes, and every 10 minutes for any not found. And it watches each camera with alerts ticked, over ONVIF, and sends what it sees to the phone as notifications:

- **Urgent: a doorbell pressed, say** (Open CCTV ticked): the doorbell sound, and from the idle screen CCTV opens by itself on that camera, saying what happened and when. Left alone, it closes after `alert_stay` seconds.
- **A person, a vehicle, movement** (alerts): a sound and a banner over the phone's own screens, with the camera's still beside the words (`alert_still`: its picture fetched the moment the alert comes, fitted to 240 x 135, and small in the list too); OK on the banner opens that camera live. Over another app, just the sound; it is listed. The doorbell has no still: CCTV opens on it anyway.
- **Each is listed** on the Notifications screen (the Message key) for 6 hours, or until opened. The same camera and kind alert at most once every 30 seconds.
- **The phone decides the rest**, as the owner set it for CCTV in Settings, App settings: Notifications (All, Alerts, Quiet, Off) and Interrupt other apps. Calls and Do not disturb always win.

![movement on the porch: a banner with the camera's still](screenshots/alert.png)
![the doorbell pressed: CCTV opens on it by itself](screenshots/doorbell.png)

How it watches: ONVIF PullPoint, the events part of ONVIF. The phone subscribes to each camera's events and asks for them with a long-held request, which the camera answers the moment something happens; it renews the subscription every minute, and takes it back when it stops. The phone opens every connection, so it needs no open port. The login is ONVIF's WS-Security digest, with the camera's own clock. Reolink cameras send a doorbell press as `RuleEngine/MyRuleDetector/Visitor`, and their AI's people, vehicle and animal detection as `MyRuleDetector/PeopleDetect` and the like; other makes' own kinds can be named by the last part of their topic (`crossed` for `LineDetector/Crossed`). A camera has room for two subscriptions at most (Reolink): a recorder or Home Assistant may hold the other, and a third is refused until one goes; the agent tries again, waiting longer each time, up to a minute. The agent has 8 MB in all (the firmware's limit), so its threads have small stacks.

## What it fetches

The cameras on the screen, while it is: their pictures and streams. To find them, a WS-Discovery probe (UDP multicast to 239.255.255.250, port 3702, answered by the cameras on the network) and each camera's ONVIF service. And its agent, all the time it runs: the event service of each camera with alerts, the pictures for alerts' stills, and the finding again.

## Tests

`make check` runs these in the simulator, each camera from a `cameras.json` as the page writes it:

- `tests/`: no cameras set.
- `tests/pictures`: four cameras, from files and from a small web server the test starts, one refusing; and a stream from a small RTSP server (`rtsp-server.py`, with a Digest login and an audio track to skip), and one whose stream refuses.
- `tests/small`: four cameras from files on a T46S's screen, one of them a grey 4:3 picture, and a fifth kept out of the tiles, reached on the whole screen.
- `tests/single`: one camera, which opens on the whole screen, a picture first and then its stream.
- `tests/discover`: with its agent not let run, the app finds four cameras from their addresses and logins, against a stand-in ONVIF camera (`tests/alerts/fakeonvif.py`, which answers WS-Discovery too, as a camera and as an NVR): a Reolink's picture from its Snap, another make's from its ONVIF snapshot with an HTTP login, a login refused, and an address where nothing answers, each shown in its box. `found.json` has no password in it; a box the owner changes is used; Look again looks again.

`make test-onvif` checks the ONVIF parts on their own: SHA-1 and the login digest, a Reolink doorbell's own answers (in `tests/alerts`, its address and our login taken out), the stream's profile, WS-Discovery's answers, logins in addresses, and the two files. `make check-alerts` runs the agent against the stand-in ONVIF camera (with a clock an hour ahead and two pull points): it finds the two cameras from their address and login, then a doorbell press opens CCTV on that camera and it closes when left alone, movement gives a banner with the camera's still that opens its camera, a second alert within 30 s is not sent, and switched off the agent gives its subscriptions back. Both are part of `make check`.

The test pictures are drawings made for these tests; the test stream (`stream.h264`) is FFmpeg's test pattern, made with `ffmpeg -f lavfi -i testsrc2=size=640x480:rate=7 -t 8 -c:v libx264 -profile:v high -bf 0 -g 28 -b:v 300k -f h264`.

## Licence

AGPL-3.0-or-later. Linked in: FFmpeg's H.264 decoder, LGPL-2.1-or-later ([LICENSE.ffmpeg](LICENSE.ffmpeg), shipped in the package; its source is the release named in the Makefile, built with the options there). And `tjpgd/`: TJpgDec R0.03 by ChaN, the JPEG decoder, under its own licence (in the head of [tjpgd/tjpgd.c](tjpgd/tjpgd.c)), unchanged but for its settings in `tjpgdcnf.h` (a 4 kB input buffer, the fastest decoding).
