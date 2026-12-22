# The RadioHead Code Plug: Schema

The RadioHead app keeps its configuration in one JSON file, the code plug: `codeplug.json` in the app's data folder (`/data/appdata/radiohead/` on the phone). This folder describes that file, so a tool or website other than the app can read, write and check it.

| File | What it covers |
|---|---|
| [`codeplug-2.json`](codeplug-2.json) | The file, format version 2: the station, settings, devices, servers, zones, and `modes` (JSON Schema 2020-12, `$id` `urn:yealink-t48s:radio:codeplug:2`) |
| [`dmr-1.json`](dmr-1.json) | `modes.dmr`, DMR section version 1: the radio id, contacts and channels (`$id` `urn:yealink-t48s:radio:dmr:1`) |
| [`ysf-1.json`](ysf-1.json) | `modes.ysf`, YSF section version 1: channels to a YSF reflector, with a DG-ID (`$id` `urn:yealink-t48s:radio:ysf:1`) |
| [`dstar-1.json`](dstar-1.json) | `modes.dstar`, D-STAR section version 1: the message and suffix sent, and channels to a reflector module (`$id` `urn:yealink-t48s:radio:dstar:1`) |
| [`sdr-1.json`](sdr-1.json) | `modes.sdr`, SDR section version 1: channels on a receiver, each a frequency, demodulator, filter and view (`$id` `urn:yealink-t48s:radio:sdr:1`) |
| [`m17-1.json`](m17-1.json) | `modes.m17`, M17 section version 1: contacts by callsign, and channels to a reflector module (`$id` `urn:yealink-t48s:radio:m17:1`) |
| [`echolink-1.json`](echolink-1.json) | `modes.echolink`, EchoLink section version 1: the operator's name and location, nodes by callsign, and channels to a node (`$id` `urn:yealink-t48s:radio:echolink:1`) |
| [`allstar-1.json`](allstar-1.json) | `modes.allstar`, AllStarLink section version 1: nodes by number, and channels to a node (`$id` `urn:yealink-t48s:radio:allstar:1`) |
| [`example.json`](example.json) | A code plug that passes all five |
| [`../tools/check-codeplug.py`](../tools/check-codeplug.py) | Checks files against the schemas, and what a schema cannot say |

**Bundled with the app:** the schema files are installed beside the program, as `/data/apps/radiohead/codeplug-2.json`, `dmr-1.json`, `ysf-1.json`, `dstar-1.json`, `sdr-1.json`, `m17-1.json`, `echolink-1.json` and `allstar-1.json`, so a phone always carries the schemas for the format its app writes.

## Getting the File On and Off the Phone

On the phone's web setup page: Apps, RadioHead, Code plug, then Download or Upload. An upload replaces the file whole, and the app reads it at once (never while transmitting). A file it cannot load changes nothing, and the screen says why.

With firmware from API level 14 the web setup page also has RadioHead's own page, Apps, RadioHead, Code plug editor: the code plug editor (`web/`, copied from radio-codeplug-editor by its `tools/to-radio.sh`), which opens the phone's code plug and saves it back the same way, so RadioHead reads it at once. Older firmware does not show it.

## Versions

- **`version` at the top** covers the top level. **Each mode's `version`** covers that section only. Each version has a schema file named after it: `codeplug-N.json`, `MODE-N.json`.
- **A version changes only when the meaning of something already there changes.** Adding a key, or a mode, does not change it, and the schema for the same version gains it.
- The app refuses a file whose top-level version is newer than it knows. A mode section newer than it knows is kept whole and not used.
- **A tool must never write a version newer than the schema it has.**

## Rules for a Tool That Writes the File

1. **Keep what you do not understand.** Any key, record or mode section a tool does not know goes back exactly as it came. The schemas allow unknown keys everywhere for this reason, and the app keeps them too.
2. **Ids are references.** Channels, contacts, servers and devices are referred to by `id`. Keep existing ids; make new ones unique. A channel's `id` and `number` are unique across the whole file, of every mode, not per section.
3. **A missing reference is not an error in the file**: a channel naming a server or contact that is not there is kept and not used. `check-codeplug.py` reports it, because it is usually a mistake.
4. **Leave out what is not set.** A missing value takes the app's default.
5. **UTF-8, unescaped.** Write `ü`, not `ü`: the app's JSON reader turns `\u` escapes beyond ASCII into `?`.
6. **Strict JSON** (RFC 8259): no trailing commas, comments, single quotes or `NaN`. The app refuses a file that is not, rather than guess.
7. **At most 1 MB.**
8. **The app's word is final.** It checks the file when it reads it. A file the schema passes but the app refuses changes nothing on the phone.

## What the App Uses Today

RadioHead 0.8.0 uses DMR, YSF, D-STAR, M17, EchoLink and AllStarLink, each over a network, and SDR receivers. Everything else is kept.

| Where | Used | Limits |
|---|---|---|
| `station.callsign` | sent when logging in; M17's source address; EchoLink's login, which EchoLink must have validated | 15 bytes; for M17, up to 9 of A-Z 0-9 - / ., no `#` |
| `settings.tx_timeout` | seconds per transmission | 1 to 600, else 180 |
| `settings.tx_audio` | `mic`, or `tone` for testing | |
| `settings.channel` | the channel last used, by id | written by the app |
| `settings.zone` | the zone in use, by id; every channel if missing | written by the app |
| `settings.codecs` | who does each codec (`dmr-ambe` for DMR and YSF, `dstar-ambe`, `codec2-3200` for M17): `auto` if missing (the AMBE vocoder device first, else an installed codec module offering it), `device` (the AMBE device only; not for Codec2), or a codec module's id, such as `radiohead.codec2`, which is then the only one used: a mode whose codec's module is not installed says so | |
| `settings.volume` | the app's own volume: the volume keys and the menu change it | 0 to 15, default 12; written by the app |
| `devices` | the network devices (`dmr-net` with module `mmdvm-net`, `m17-net` with module `m17-net`, each with its active `server`) and the vocoder (`ambe`): a DVstick found by USB `vid` and `pid` (`"type": "usb"`, the default), or with `"type": "udp"` an AMBEserver at `host` and `port` (2460 if missing), such as AMBEserverPP, which carries the same packets over the network; and a RadioFoundry radio (`rfoundry`), found by its programming cable's USB `vid` and `pid` ([RADIOFOUNDRY.md](../RADIOFOUNDRY.md)) | first 8 |
| `servers` | `mmdvm-net`: a DMR master or XLX reflector speaking the MMDVM homebrew protocol. `options` is sent at login (RPTO). `ysf-net`: a YSF reflector (port 42000 if missing). `ubersdr`: an UberSDR receiver at `url`, with a `password` only if it asks for one. `dstar-net`: a D-STAR reflector, its callsign (as `XLX123`, `XRF123` or `DCS001`) in `designator`, reached by `protocol` `dextra` (port 30001 if missing) or `dcs` (30051), `dcs` if missing and the designator starts DCS. `m17-net`: an M17 reflector (port 17000 if missing), with an optional `designator`. `echolink-net`: an EchoLink addressing server, as `servers.echolink.org` (port 5200 if missing), with the station's EchoLink `password`, sent as an MD5 answer to the server's challenge (`login: plain` for the old login, which sends it as it is); through an EchoLink proxy: with no `proxy_host`, a public one the app chooses from EchoLink's list (www.echolink.org/proxylist.jsp, nearest first, the next if one is busy or not there), with an empty one none (direct: UDP 5198 and 5199 must reach the phone), else that proxy, at `proxy_port` (8100) with `proxy_password` (`PUBLIC`); `rtp_port` and `peer_rtp_port` are for testing only. `allstar-net`: AllStarLink as an app; with `auth: app` (the default) the station's AllStarLink portal callsign (`station.callsign`) and `password` get a one-time token from `api.allstarlink.org` for each call, over HTTPS checked against the phone's CA list; with `auth: iax`, a fixed IAX user the node has given you (`iax_user`, default `allstar-public`) and its secret as `password`; `token_url` is for testing only | first 16; host and password 63 bytes, options 127 |
| `modes.dmr.radio_id` | the station's DMR id, sent at login | 7 digits, or 9 with a hotspot suffix |
| `modes.dmr.id_lookup` | where the names of callers not in the contacts are asked for, the caller's id appended: dv-lists (`https://dv-lists.big-cdn.com/v1/dmr/id/`, from RadioID) if missing, nowhere if empty. Each caller is asked for once and kept in memory, never on flash: a name for a day, an unknown id for an hour | 239 bytes |
| `modes.dmr.contacts` | talkgroups (`call: group`) and people (`call: private`) | first 256 with an id of their own |
| `modes.dmr.channels` | channels with a `server` (or none: the active one), a `slot` and a `contact` | up to 100 of every mode |
| `modes.ysf.channels` | channels with a `server` (or none: the active one) and a `dg_id` (0 to 99, 0 if missing); every call is to ALL | up to 100 of every mode |
| `modes.dstar.message`, `.suffix` | the text message in the slow data (and in DCS's packets); MY's suffix | 20 and 4 characters |
| `modes.dstar.channels` | channels with a `server` (or none: the active one), a `reflector_module` (A to Z) and `ur` (CQCQCQ if missing) | up to 100 of every mode |
| `modes.sdr.directory` | the public list of receivers, offered after the code plug's: UberSDR's if missing, none if empty | |
| `modes.sdr.channels` | channels with a `server` (or none: the active one), a `frequency` (0 to 30 MHz), a `demod` (`usb`, `lsb`, `cwu`, `cwl`, `am`), a `bandwidth` (Hz, the nearest of the demodulator's filters) and a `span` (the waterfall's width, Hz) | up to 100 of every mode |
| `modes.m17.contacts` | callsigns to talk to; `ALL` (or `@ALL`) is everyone; `#` first, as in `#PARROT`, is a service | first 256 with an id and a callsign; one M17 cannot carry refuses the file |
| `modes.m17.channels` | channels with a `server` (or none: the active one), a `reflector_module` (A to Z), a `can` (0 to 15, 0 if missing) and a `contact` | up to 100 of every mode |
| `modes.echolink.name`, `.location` | the operator's name, sent to each node with the callsign; where the station is, told to the addressing server | name 39 bytes, location 30 ASCII characters |
| `modes.echolink.accept_calls` | answer a station that calls, when not in a QSO | default `true` |
| `modes.echolink.contacts` | nodes by `callsign`: a station, a link or repeater (`-L`, `-R`), or a conference (`*ECHOTEST*`); `node` is shown, not used to connect | first 256 with an id and a callsign; up to 15 of A-Z 0-9 * - / ., else the file is refused |
| `modes.allstar.contacts` | nodes by `node` number, with `host` and `port` (4569) for one not in the AllStarLink directory | first 256 with an id and a node; 1 to 7 digits, else the file is refused |
| `zones` | each with an `id`, a `name` and its `channels` by id, of any mode, a channel in as many as you like. In a zone, the channel list shows its channels of every mode in the zone's order, and up and down on the main screen step through them, changing mode where the next is of another; with every channel, they are the current mode's, by number. Left and right on the main screen change zone, onto its first channel unless the one in use is in it; in the channel list, Zones opens a list of the zones to pick one from, and left and right change zone, without changing channel; on the T48S the zone on the main screen opens the list when touched. Ids the app does not have are passed over | first 64 with an id of their own |
| `modes.allstar.channels` | channels with a `server` (or none: the active one) and a `contact`, the node to connect to | up to 100 of every mode |
| `modes.allstar.client_id` | the app's App Authentication client id | made once by the app, then kept |
| `modes.echolink.channels` | channels with a `server` (or none: the active one) and a `contact`, the node to connect to | up to 100 of every mode |

Ids are up to 23 bytes, names 39; the app cuts longer ones short when it reads the file.

**Calls heard** are named from the DMR contacts. A caller with no contact is shown by the id the network sent, unchanged. There is no DMR ID database yet.

**Choosing a channel with a `server`** logs in to that server if it is not the active one. **Choosing a channel of another mode** changes the setup: DMR, YSF, D-STAR, M17, EchoLink, AllStarLink or an SDR receiver.

**M17 calls heard** are named from the M17 contacts by callsign; any other caller is shown by the callsign received. **A call to `ALL`** goes to the BROADCAST address, or, when the server has a `designator` such as `M17-XYZ`, to `M17-XYZ C` for module C: older reflectors pass on only a stream addressed to their module, and newer ones make it BROADCAST. The reflector module is part of the connection, so a channel on another module connects again. On the phone the module can also be changed while on a channel, as a talkgroup can in DMR: that changes the channel until it is saved to it (Menu, Save to memory), which writes its `reflector_module`.

**The talkgroup list on the phone** shows the contacts of the server in use: those its channels use, and those no channel uses. A talkgroup only one network has belongs on a channel for that network's server; one with no channel is offered on every server.

**EchoLink** logs the station in to the addressing server as BUSY, looks the channel's node up there and holds a QSO with it: the node is part of the connection, so choosing another connects again, and the Node list on the phone does the same until the channel is saved (Menu, Save to memory). What the node sends is a call from it, ended by a gap. Not in a QSO (Menu, Disconnect; a node that ends one; or a channel's node not found yet), it stays logged in and answers a station that calls it, once the addressing server says that station is logged in from where it calls; in a QSO, another caller is sent BYE. It needs UDP ports 5198 and 5199 to reach the phone: a router that does not pass the node's answers back, or that keeps callers out, needs them forwarded to it, or the station can go through an EchoLink proxy instead, which needs neither.

**AllStarLink** connects as an app, not a node: no node number of its own and no registration. It finds the channel's node in the AllStarLink directory (DNS) unless the contact gives an address, and calls it over IAX2 (UDP 4569, out from the phone, so nothing need be forwarded) with G.711 audio. What the node sends is a call from it, ended by a gap; Mute keys the node. A node that hangs up or refuses is not called again until Reconnect; a lost network connection is tried again.

**YSF** links to a YSF reflector (as YSFGateway does: a poll every 5 s) and sends System Fusion's V/D mode 2 ("DN"), whose voice is DMR's AMBE+2, so the same vocoder serves it. A reflector is one room: every call is to ALL, with the channel's DG-ID. Calls heard are named by the callsign they carry, and the gateway they came through. Voice Wide (full rate) calls are shown but not heard: the vocoder has no rate for them.

**D-STAR** links to a reflector module as a dongle would (our callsign with module D), over DExtra or DCS, and sends UR (CQCQCQ), RPT1 us and RPT2 the reflector and its module, with the message in the slow data. The vocoder runs at D-STAR's rate while D-STAR is chosen. Calls heard are named by MY and its suffix, with the message they carry.

**An SDR receiver** is listened to, never transmitted on. The receiver demodulates; RadioHead plays its sound and draws its waterfall with the same code as the UberSDR app (lib/sdr in this repository), tuned the same way: the arrows by the step, a band, a mode, a filter, a zoom, a tap on the waterfall. Saving keeps the frequency, demodulator, filter and view in the memory, or in a new one.

**XLX reflectors** usually listen on port 62030. A group call to 4001 to 4026 links modules A to Z, 4000 unlinks, and talkgroup 9 is the linked module.

## Checking a File

```
pip install jsonschema
python3 apps/radiohead/tools/check-codeplug.py codeplug.json
```

It prints `good`, or each problem with where it is. A website can use the schema files directly with any JSON Schema 2020-12 validator: load all eight, as `codeplug-2.json` refers to the mode schemas (`dmr-1.json`, `ysf-1.json`, `dstar-1.json`, `sdr-1.json`, `m17-1.json`, `echolink-1.json`, `allstar-1.json`) by their `$id`.
