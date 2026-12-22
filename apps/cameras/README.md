# CCTV

Up to four network cameras on the phone's screen, as tiles or one at a time on the whole screen, and alerts from them while the phone is idle: the doorbell opens CCTV on that camera by itself. In the tiles each camera is shown by fetching its JPEG picture address again and again, which works with any camera that has one (most ONVIF cameras do, as do Reolink, Hikvision and Dahua). A camera on the whole screen plays its H.264 stream (RTSP) instead, if it has a stream address, and falls back to its pictures if the stream fails.

![four cameras, one refusing](screenshots/tiles.png)
![one camera's stream on the whole screen](screenshots/stream.png)
![one camera's pictures on the whole screen](screenshots/full.png)

## Settings

The addresses are long, so they are easiest to paste in on the phone's web page (Apps, CCTV, Settings). They can also be typed on the phone, with its keyboard, in Settings, App settings, CCTV.

| Setting | Default | |
|---|---|---|
| `cam1_name` to `cam4_name` | `Camera 1` to `Camera 4` | what the screen calls each camera |
| `cam1_url` to `cam4_url` | empty | each camera's picture address: a URL that answers with a JPEG |
| `cam1_rtsp` to `cam4_rtsp` | empty | each camera's stream address, `rtsp://`, H.264, for the whole screen. A camera with neither address is left out; one with a stream only says so in its tile |
| `interval` | `1000` | one camera on the whole screen: a new picture every this many milliseconds, 100 or more. 125 asks for 8 a second |
| `interval_tiles` | `1000` | the same for each camera in the tiles, where four share the phone's processor |
| `fill` | off | fill each box, cutting the edges off the picture, rather than showing all of it with black bars |
| `deblock` | on | the H.264 deblocking filter for streams: off saves a fifth of the processor, for blockier pictures |
| `cam1_alerts` to `cam4_alerts` | empty | what each camera should [alert](#alerts) on: `visitor` (a doorbell pressed), `people`, `vehicle`, `animal`, `face`, `package`, `motion`, with commas between, or `all`. Empty: no alerts from it |
| `cam1_onvif` to `cam4_onvif` | empty | its ONVIF address, `http://user:password@host:port/onvif/device_service`. Empty: the stream address's host and login, on port 8000 (Reolink's) |
| `alert_urgent` | `visitor` | the kinds that open CCTV by themselves; the rest are alerts, with a banner |
| `alert_still` | on | an alert's banner shows the camera's picture at that moment, from its picture URL |
| `alert_stay` | `60` | seconds CCTV stays open after an alert opened it, if nobody touches it; 0 stays |

An address can be `http://` or `https://`, with a login in it as `http://user:password@host/path` (Basic or Digest, whichever the camera asks for), or the login in its query as Reolink's are:

```
https://192.168.1.75/cgi-bin/api.cgi?cmd=Snap&channel=0&rs=abc123&user=admin&password=secret
```

A stream address takes its login the same way, as a Reolink's sub stream:

```
rtsp://admin:secret@192.168.1.75:554/Preview_01_sub
```

Use a camera's second (sub) stream, at about 640 x 480: the phone decodes H.264 in software, and a main stream of 1080p or more is too much for it. Passwords are kept as the rest of the setting is, in plain text. Over `https://` the camera's certificate is not checked: cameras on a home network make their own. The TLS itself is the firmware's (its TLS helper, `t48-tls`), so CCTV carries none of its own.

## Use

- **Tiles:** one box per camera. Touch one, or pick it with the arrows and press OK, to have it on the whole screen. A lamp by each name: green, pictures coming; red, the last fetch failed (why is written over the picture); amber, waiting for the first.
- **The whole screen:** a camera with a stream address plays its stream; its tile's picture is shown bigger until the stream's first key picture comes, up to the camera's key picture interval. A touch or OK shows the camera's name, whether it is the stream or pictures (and how often they are asked), and their size, for 5 seconds. How many pictures a second came goes to the phone's log when the camera leaves the whole screen. If the stream fails it says why, shows pictures, and tries the stream again after 2 seconds, then less often, every 20 seconds at most. Previous, Tiles and Next (or left and right) move about. X goes back to the tiles, and from the tiles X closes the app.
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

CCTV has an agent (firmware with app API 12): a small second program, `cameras-agent`, that the phone runs in the background once the owner lets it (Settings, App settings, CCTV, Run in the background). It watches each camera with something in its "Alert on" setting, over ONVIF, and sends what it sees to the phone as notifications:

- **A doorbell pressed** (`visitor`, urgent by `alert_urgent`): the doorbell sound, and from the idle screen CCTV opens by itself on that camera, saying what happened and when. Left alone, it closes after `alert_stay` seconds.
- **A person, a vehicle, movement** (alerts): a sound and a banner over the phone's own screens, with the camera's still beside the words (`alert_still`: its picture URL fetched the moment the alert comes, fitted to 240 x 135, and small in the list too); OK on the banner opens that camera live. Over another app, just the sound; it is listed. The doorbell has no still: CCTV opens on it anyway.
- **Each is listed** on the Notifications screen (the Message key) for 6 hours, or until opened. The same camera and kind alert at most once every 30 seconds.
- **The phone decides the rest**, as the owner set it for CCTV in Settings, App settings: Notifications (All, Alerts, Quiet, Off) and Interrupt other apps. Calls and Do not disturb always win.

How it watches: ONVIF PullPoint, the events part of ONVIF. The phone subscribes to each camera's events and asks for them with a long-held request, which the camera answers the moment something happens; it renews the subscription every minute, and takes it back when it stops. The phone opens every connection, so it needs no open port. The login is ONVIF's WS-Security digest, with the camera's own clock. Reolink cameras send a doorbell press as `RuleEngine/MyRuleDetector/Visitor`, and their AI's people, vehicle and animal detection as `MyRuleDetector/PeopleDetect` and the like; other makes' own kinds can be named by the last part of their topic (`crossed` for `LineDetector/Crossed`). A camera has room for two subscriptions at most (Reolink): a recorder or Home Assistant may hold the other, and a third is refused until one goes; the agent tries again, waiting longer each time, up to a minute.

## What it fetches

Only the addresses in its settings, while it is on the screen; and its agent, the ONVIF address of each camera with alerts, all the time it runs.

## Tests

`make check` runs four sets in the simulator:

- `tests/`: no cameras set.
- `tests/pictures`: four cameras, from files and from a small web server the test starts, one refusing; and a stream from a small RTSP server (`rtsp-server.py`, with a Digest login and an audio track to skip), and one whose stream refuses.
- `tests/small`: four cameras from files on a T46S's screen, one of them a grey 4:3 picture.
- `tests/single`: one camera, which opens on the whole screen, a picture first and then its stream.

`make test-onvif` checks the ONVIF parts on their own: SHA-1 and the login digest, addresses, and a Reolink doorbell's own answers (in `tests/alerts`, its address and our login taken out). `make check-alerts` runs the agent against a stand-in ONVIF camera (`tests/alerts/fakeonvif.py`, with a clock an hour ahead and two pull points): a doorbell press opens CCTV on that camera and it closes when left alone, movement gives a banner with the camera's still that opens its camera, a second alert within 30 s is not sent, and switched off the agent gives its subscriptions back. Both are part of `make check`.

The test pictures are drawings made for these tests; the test stream (`stream.h264`) is FFmpeg's test pattern, made with `ffmpeg -f lavfi -i testsrc2=size=640x480:rate=7 -t 8 -c:v libx264 -profile:v high -bf 0 -g 28 -b:v 300k -f h264`.

## Licence

AGPL-3.0-or-later. Linked in: FFmpeg's H.264 decoder, LGPL-2.1-or-later ([LICENSE.ffmpeg](LICENSE.ffmpeg), shipped in the package; its source is the release named in the Makefile, built with the options there). And `tjpgd/`: TJpgDec R0.03 by ChaN, the JPEG decoder, under its own licence (in the head of [tjpgd/tjpgd.c](tjpgd/tjpgd.c)), unchanged but for its settings in `tjpgdcnf.h` (a 4 kB input buffer, the fastest decoding).
