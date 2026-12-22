# ubersdr tests

`stub.py` is a stand-in UberSDR receiver for the simulator. It needs only
python3 and its standard library. It listens on `127.0.0.1:18080` and speaks
enough of the live protocol for the app to tune, draw a waterfall and play
audio.

## Running it

From this app's folder, before `make check`:

```
rm -f tests/messages.log
python3 tests/stub.py &
```

The stub prints the address it is listening on and the log it writes. Leave it
running for the whole test run, then stop it with `kill %1` or by its PID.
`tests/ubersdr.conf` points both settings at it:

```
my_receiver=http://127.0.0.1:18080/
directory=http://127.0.0.1:18080/api/instances
password=
```

The app's Makefile copies that file to `build/sim/apps/ubersdr.conf` for
`make check`.

## What it serves

- `GET /api/instances` returns `tests/fixtures/instances.json` byte for byte:
  three receivers, the first (distance 0) being this stub at
  `http://127.0.0.1:18080/`, the other two with `https://` addresses. This is
  the list the app shows.
- `POST /connection` accepts `{"user_session_id":...,"password":...}` and
  answers `{"client_ip":"127.0.0.1","allowed":true,"session_timeout":3600,
  "max_session_time":3600,"bypassed":false,"vfos":2}`. The session is logged;
  the password itself is never written.
- `WS /ws` sends a JSON status message and then a binary frame every 20 ms.
  Each frame is a 21-byte little-endian header (u64 timestamp, u32 sample
  rate 12000, u8 channels 1, f32 power, f32 noise) followed by the 172-byte
  Opus packet in `tests/fixtures/opus.pkt`. It logs `tune`, `set_mute`,
  `set_agc` and any other JSON the app sends, and answers `set_mute` with
  `{"type":"mute_updated","info":{"muted":true}}`.
- `WS /ws/user-spectrum` sends a gzipped JSON config in a binary frame, then
  binary8 SPEC frames every 100 ms. The config is the live shape:
  `binBandwidth` 29296.875, `binCount` 1024, `centerFreq` 15000000,
  `defaultBinBandwidth` 29296.875, `defaultBinCount` 1024, `sessionId`
  "test", `totalBandwidth` 30000000, `type` "config". Each SPEC frame has the
  22-byte header (magic "SPEC", version 1, flags, u64 timestamp,
  u64 centre) and 1024 uint8 bins in radiod's FFT order, positive half then
  negative, as the live server sends them. The first frame is full (flags 3); later
  frames are deltas (flags 4), with a full frame every 40 rows. Three
  carriers move across a noise floor so the waterfall changes.
  `zoom` and `pan` are logged, change the centre or span, and are followed by
  a new config and a fresh full row. `reset` returns to the full 30 MHz view.
- `GET /` answers a short text line, useful for checking the port is up.

Every client JSON message is appended to `tests/messages.log` as one JSON
object per line, with `time`, `socket` (`audio` or `spectrum`) and the
message's own fields. Connection attempts add `"socket":"connection"`. A
simulator script can read the file with `run grep`.

## Expected simulator scripts

The app test scripts are written with the UI. These are the steps they should
cover.

### The list and My receiver

1. `waitframe 5000`, `expect app`, wait for the directory fetch. The receiver opens on a 200 kHz view around 14.074 MHz; a band tap sets its own span.
2. `shot build/list.png`, expect three rows and the local stub at distance 0.
3. Select My receiver with the down key and OK (or a touch on its row), wait
   for the connecting state to clear, and take `shot build/myreceiver.png`.
4. Confirm from `tests/messages.log` that `/connection` was called and that
   `/ws` and `/ws/user-spectrum` connected.
5. Check the other two entries show their `https://` addresses and load
   status, without connecting to them.

### The waterfall and zoom

1. From the receiver view, wait about 1.5 s for rows, then
   `shot build/waterfall.png`.
2. Zoom in with the zoom soft key or key; `run grep -q '"type":"zoom"'
   tests/messages.log`. The screen should show a narrower span and the
   waterfall should keep drawing, with the rows already there rescaled to the
   new view.
3. Pan left and right; `run grep -q '"type":"pan"' tests/messages.log`. The
   centre should move and the waterfall should settle without a gap.
4. Reset to the full span and check the span label returns to 30 MHz.

Once the layout is fixed, add `waitpixel` checks for the spectrum area and
the carrier trail, and take a before and after pair for the pull request.

### Modes and filters

1. Cycle USB, LSB, CW and AM with the mode key or soft keys.
2. After each, `run grep -q '"type":"tune"' tests/messages.log`, and check the
   logged `mode`, `bandwidthLow` and `bandwidthHigh` match what the screen
   says.
3. Check the filter edges on CW are narrower than on SSB, and that AM is
   centred.
4. Leave it on USB for the screenshots.

### Mute and volume

1. Press the phone's Mute key or the app's mute soft key.
2. `run grep -q '"type":"set_mute"' tests/messages.log`; the app should show
   muted and the stub answers `mute_updated`.
3. Unmute and check the second `set_mute` in the log.
4. Change volume with the volume keys and check the app's own level bar and
   that audio frames keep arriving in between.

### T46S, 480x272, keys and soft keys

The T46S has no touch. `make check` runs `tests/small/*.script` itself with
`--model t46s` after the T48S scripts, and:

1. `expectstate appsize 480x272`.
2. Check the labels under the soft keys on the screenshot. The first page is
   Mode, Filter, Band, More; soft4 opens Step, Mute, Zoom, Back.
3. Use `key soft1` to `key soft4`, `key up`, `key down`, `key ok` and `key x`
   for everything the big screen does by touch. Up and down zoom, left and
   right tune (a held key scrolls faster), and X backs out one level; a
   second X goes to `waitscreen launcher 3000`. `key hash` changes the step.
4. Take `build/t46s-list.png`, `build/t46s-waterfall.png` and
   `build/t46s-controls.png` for the pull request.

## Limitations

The stub has no TLS, no password checking and no session limit; it exists to
be predictable. It always reports the same Opus packet and a receiver from
10 kHz to 30 MHz; the spectrum starts at the view the app asks for, and
`reset` returns to the full 30 MHz span. The directory is a fixture, not a
live fetch. It is not used on the phone.
