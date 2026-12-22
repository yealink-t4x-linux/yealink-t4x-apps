# UberSDR

Listen to and tune UberSDR receivers on the phone: the public list from [instances.ubersdr.org](https://instances.ubersdr.org/), or your own receiver, with a wide HF waterfall, USB, LSB, CW-U, CW-L and broadcast AM, filters, bands, mute and volume. Issue [#5](https://github.com/yealink-t4x-linux/yealink-t4x-apps/issues/5), epic [#38](https://github.com/yealink-t4x-linux/yealink-t4x-apps/issues/38).

![the receiver list](screenshots/list.png)
![the waterfall](screenshots/waterfall.png)
![zoomed, keeping the history](screenshots/zoom.png)
![17 m](screenshots/band.png)
![the T46S](screenshots/t46-rx.png)
![the T46S controls](screenshots/t46-controls.png)
![on the phone](screenshots/on-phone.png)
![MW](screenshots/mw.png)

The list shows **My receiver** first, from the `my_receiver` setting, then the public receivers sorted by distance, each with its callsign, location, distance and free slots. The receiver screen opens with a 200 kHz view around the tuned frequency, which resolves FT8 and the other narrow modes; zoom out for any band or the whole 0-30 MHz view at 1024 bins. It has a frequency scale and a tuning marker, and the waterfall colours follow each row's noise floor. It keeps 100 seconds of rows and asks the receiver for two and a half times the displayed span, so there is data at the edges; zooming or panning rescales the rows already on screen until fresh rows arrive. The receiver does the DSP and demodulation; the app draws the spectrum and plays the audio.

## Keys and touch

On the T48S (800x480, touch): tap a receiver to listen, tap the waterfall to tune, drag it to pan, tap a band, a mode, BW, Step, - or + for zoom, Mute or Vol. Tap the frequency to type it in kHz on the phone's keyboard. The arrows tune by the step, and holding one scrolls faster the longer it is held; up and down zoom in and out; `#` and Step change the step: 0.1k, 1k, 3k, 5k, 9k, 10k, 100k and 1M. X is back to the list, then closes the app.

On the T46S (480x272, no touch, four soft keys): the arrows tune and zoom as above, OK opens the kHz entry, X goes back. The first soft key page is Mode, Filter, Band and More; More opens Step, Mute, Zoom and Back. `*` still mutes and `#` changes the step; the phone's volume keys set the loudness. The list's soft keys are Refresh, My rx, Open and Close.

| Mode | Filters |
|---|---|
| USB, LSB | 1.8, 2.4, 2.7, 3.0 kHz |
| CW-U, CW-L | 250, 500 Hz around a 700 Hz pitch |
| AM | 6, 9, 12 kHz for broadcast |

Bands: 160, 80, 60, 40, 30, 20, 17, 15, 12 and 10 m, plus MW and SW for broadcast. A band sets the frequency, mode, filter, step and a span around it: MW tunes in 9 kHz steps and SW in 5 kHz, the broadcast channel spacings. Free tuning goes anywhere in 0-30 MHz. The header shows the receiver's callsign; the list shows its antenna name and location.

## Settings

| Key | |
|---|---|
| My receiver | Its address on your network. Default `http://ubersdr.lan/`. |
| Receiver list | The directory, default `https://instances.ubersdr.org/api/instances`. Cached for an hour. |
| Password | Only if the receiver asks for one. Sent in the session request and the sockets. |

## What it speaks

- `POST /connection` with a session UUID, then `/ws?frequency=&mode=&bandwidthLow=&bandwidthHigh=&user_session_id=&format=opus&version=2` for control and audio, and `/ws/user-spectrum?...&mode=binary8` for the spectrum. The audio is Opus, 12 kHz mono, 20 ms packets with a 21-byte header; the spectrum is a gzipped JSON config then `SPEC` binary8 rows and deltas. The bins arrive in radiod's FFT order, positive half then negative, so the app rotates them by half before drawing.
- Control is JSON: `tune` carries the frequency, mode and both filter edges; `zoom` the centre and Hz per bin; `pan` the centre; `set_mute` the mute. The server does the DSP.
- One session, two sockets, both closed on PAUSE and reopened on RESUME. A refusal is shown with the receiver's reason; there is no reconnect loop.
- `https://` and `wss://` go through the firmware's TLS helper (`t48-tls`, app API 12), which checks the certificate against the phone's CA store: the app carries no TLS of its own. The simulator's tests use `file://` and plain `http://`/`ws://`.
- The waterfall keeps its rendered rows, so a new frame costs one row and a copy; the screen is drawn only when its contents change. The passband is a translucent slice over the waterfall.

## On the phone

Tried on the T48S on 2026-12-09: the real directory over https, My receiver over the LAN, and WESSEX over wss. The waterfall, the passband, the S-meter and the audio service were running; the audio itself is for ears to judge. The photographs are WESSEX on 40 m and MW on My receiver.

## T46S

The manifest says `"screen": "any"`, so the app draws at 480x272 on the T46S and at 800x480 on the T48S, with the shell's small layout, four soft keys and no touch. The simulator runs the T46S script; the T46S phone is next.

## What it does not do

No transmit, no recording, no IQ stream, no background listening. Audio needs a shell at API level 4 or later; the waterfall still runs without it. The phone's own Mute key stays with the phone; mute is the on-screen button or `*`. The directory is a snapshot, refreshed on request.

## How it is made

`main.c` pumps the UI; `ui.c` is the list and the receiver screen, for both screen sizes; `audio.c` plays what the session decodes into the 16 kHz sound ring, with the volume and mute. The receiver itself is in [lib/sdr](../../lib/sdr), shared with the RadioHead app so both behave alike: the session and its two sockets, Opus, the spectrum frames, the HTTP/HTTPS and WebSocket layers, the receiver directory, the waterfall, the band, mode and step tables and the tuning rules.

## Tests

`make check` runs the simulator against `tests/stub.py`, a plain HTTP and WebSocket receiver with a directory, Opus frames and a synthetic waterfall, at both screen sizes. The stub records the `tune`, `zoom`, `pan` and `set_mute` messages it receives.

## Licence

AGPL-3.0-or-later, as libt48 is. The phone build links libopus (BSD-3-Clause) and zlib (the zlib licence); its TLS is the firmware's. The UberSDR protocol and the receivers belong to their owners; the app ships no server code, and the directory's contents are fetched when the app runs.
