# RadioHead

A radio control head for the phone. Lift the handset or use the speaker, hold Mute to talk.

| Mode | How |
|---|---|
| DMR over IP | to a DMR master (homebrew protocol), talkgroups and private calls |
| YSF over IP | to a YSF reflector, V/D mode 2 |
| D-STAR over IP | to a reflector over DExtra or DCS, with the slow-data message |
| M17 over IP | to an M17 reflector, with the [Codec2 module](../radiohead.codec2) installed |
| EchoLink | a QSO with a node or conference, GSM in software, direct or through a proxy |
| AllStarLink | as an app, to a node |
| SDR receiver | listen to an UberSDR receiver, with a waterfall |
| RadioFoundry radio | a DM-32UV on its programming cable, as its control head ([RADIOFOUNDRY.md](RADIOFOUNDRY.md)) |

![Main screen](screenshots/main.png) ![A call](screenshots/rx.png)
![Modes](screenshots/modes.png) ![SDR receiver](screenshots/sdr.png)
![A RadioFoundry radio](screenshots/rfoundry.png) ![On a T46S](screenshots/t46.png)

DMR, YSF and D-STAR need AMBE: a DVstick on the phone's USB socket, an AMBEserver on the network, or a codec module ([MODULES.md](MODULES.md)).

## Settings

Everything is in the app's code plug, `codeplug.json`: the station, the servers, the vocoder and other devices, the channels and the zones. Its format is in [schema/README.md](schema/README.md), with an example. Edit it on the web setup page (Apps, RadioHead, Code plug editor, from firmware API level 14), or download it there, edit it and upload it again. RadioHead reads it again as soon as it changes.

## What it fetches

- The servers in the code plug, and the AMBEserver if one is set.
- DMR callers' names: <https://dv-lists.big-cdn.com/v1/dmr/id/>, one ID at a time, unless the code plug names another lookup.
- EchoLink: its addressing servers, and the public proxy list <https://www.echolink.org/proxylist.jsp> when a proxy is chosen for you.
- AllStarLink: a token from <https://api.allstarlink.org/v1/appauth/request>.
- UberSDR: the public receiver list <https://instances.ubersdr.org/api/instances>, and the receiver you pick.

## Building and testing

```
make                 # build/arm/radiohead/radiohead
make package         # build/radiohead-VERSION.t48app
make check           # unit tests, then the simulator tests in tests/net (net-test.sh)
```

The simulator tests run the app against test servers for every mode (tools/), and against a stand-in RadioFoundry radio. `RFEMU_PTY` adds the real RadioFoundry firmware in DM32EMU (RADIOFOUNDRY.md, Testing).

## Licence

AGPL-3.0-or-later. GSM 06.10 is libgsm (its licence in `LICENSE.gsm` in the package). The code plug editor in `web/` vendors Bootstrap (MIT, in `web/vendor`).
