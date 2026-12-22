# lib/sdr: listening to an SDR on the network

Shared by the UberSDR app and the RadioHead app, so both behave the same way: one waterfall, one set of tuning rules, one client for each kind of receiver. Any other app can use it too.

| File | What |
|---|---|
| [sdr.h](sdr.h) | Everything an app calls |
| [spectrum.c](spectrum.c) | The spectrum store: 100 s of rows, each with the view it was taken in. It can sit in shared memory (RadioHead's service fills it, its UI draws it) |
| [waterfall.c](waterfall.c) | Draws the store for a view: colours over each row's noise floor, rows kept rendered, old rows rescaled after a zoom or pan, the passband, the marker and the scale |
| [tune.c](tune.c) | The modes, filters, steps and bands, and how tuning, a band, a zoom or a pan moves the frequency and the view together |
| [sdr.c](sdr.c) | The services, and the calls that reach whichever a session is with |
| [ubersdr.c](ubersdr.c), [ubersdr_spectrum.c](ubersdr_spectrum.c), [ubersdr_list.c](ubersdr_list.c) | UberSDR: the session (`/connection`, the audio and spectrum WebSockets, Opus), its spectrum frames, and its public receiver list |
| [http.c](http.c), [ws.c](ws.c) | HTTP and WebSocket clients; `https://` and `wss://` through the firmware's TLS helper (app API 12) |

## Using it in an app

```make
include ../../lib/sdr/sdr.mk          # before app.mk
LDLIBS += -lopus -lz
```

`https://` and `wss://` need the firmware's TLS helper, so the app's manifest needs `"api": 12` or later. The app links no TLS library.

Then: an `sdr_spectrum` and `sdr_state` initialised, an `sdr_sink` for the sound (at the rate you want) and the signal level, `sdr_start()` with a service, an address and an `sdr_params` (from an `sdr_tuner` with `sdr_params_from()`), and `sdr_send()` with whatever each tuner change returns. Draw with `sdr_waterfall_draw()`, `sdr_waterfall_passband()` and `sdr_waterfall_scale()`.

## Adding another kind of receiver

Write a file like `ubersdr.c` that fills an `sdr_service`: `start` (on a thread of its own: connect, then put spectrum rows into the store under its lock and sound into the sink), `stop`, `tune`, `zoom`, `pan` and `mute`, none of them blocking, and if it has a public list of receivers, `list_url` and `list` (which may block: apps call it on a thread). Add it to the table in `sdr.c` and to `SDR_SRC` in `sdr.mk`. Apps then reach it by its id: in RadioHead's code plug, a server whose `module` is that id.
