# The Radio Code Plug: Schema

The Radio app keeps its configuration in one JSON file, the code plug: `codeplug.json` in the app's data folder (`/data/appdata/radio/` on the phone). This folder describes that file, so a tool or website other than the app can read, write and check it.

| File | What it covers |
|---|---|
| [`codeplug-2.json`](codeplug-2.json) | The file, format version 2: the station, settings, devices, servers, zones, and `modes` (JSON Schema 2020-12, `$id` `urn:yealink-t48s:radio:codeplug:2`) |
| [`dmr-1.json`](dmr-1.json) | `modes.dmr`, DMR section version 1: the radio id, contacts and channels (`$id` `urn:yealink-t48s:radio:dmr:1`) |
| [`example.json`](example.json) | A code plug that passes both |
| [`../tools/check-codeplug.py`](../tools/check-codeplug.py) | Checks files against the schemas, and what a schema cannot say |

**Bundled with the app:** both schema files are installed beside the program, as `/data/apps/radio/codeplug-2.json` and `dmr-1.json`, so a phone always carries the schemas for the format its app writes.

## Getting the File On and Off the Phone

On the phone's web setup page: Apps, Radio, Code plug, then Download or Upload. An upload replaces the file whole, and the app reads it at once (never while transmitting). A file it cannot load changes nothing, and the screen says why.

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
6. **At most 1 MB.**
7. **The app's word is final.** It checks the file when it reads it. A file the schema passes but the app refuses changes nothing on the phone.

## What the App Uses Today

Radio 0.2.2 uses DMR over a network only. Everything else is kept.

| Where | Used | Limits |
|---|---|---|
| `station.callsign` | sent when logging in | 15 bytes |
| `settings.tx_timeout` | seconds per transmission | 1 to 600, else 180 |
| `settings.tx_audio` | `mic`, or `tone` for testing | |
| `settings.channel` | the channel last used, by id | written by the app |
| `settings.volume` | the app's own volume: the volume keys and the menu change it | 0 to 15, default 12; written by the app |
| `devices` | the network device (`mmdvm-net`, with its active `server`) and the vocoder (`ambe`, found by USB `vid` and `pid`) | first 8 |
| `servers` | `mmdvm-net`: a DMR master or XLX reflector speaking the MMDVM homebrew protocol. `options` is sent at login (RPTO) | first 16; host and password 63 bytes, options 127 |
| `modes.dmr.radio_id` | the station's DMR id, sent at login | 7 digits, or 9 with a hotspot suffix |
| `modes.dmr.contacts` | talkgroups (`call: group`) and people (`call: private`) | first 256 with an id of their own |
| `modes.dmr.channels` | channels with a `server` (or none: the active one), a `slot` and a `contact` | up to 100 |

Ids are up to 23 bytes, names 39; the app cuts longer ones short when it reads the file.

**Calls heard** are named from the DMR contacts. A caller with no contact is shown by the id the network sent, unchanged. There is no DMR ID database yet.

**Choosing a channel with a `server`** logs in to that server if it is not the active one.

**The talkgroup list on the phone** shows the contacts of the server in use: those its channels use, and those no channel uses. A talkgroup only one network has belongs on a channel for that network's server; one with no channel is offered on every server.

**XLX reflectors** usually listen on port 62030. A group call to 4001 to 4026 links modules A to Z, 4000 unlinks, and talkgroup 9 is the linked module.

## Checking a File

```
pip install jsonschema
python3 apps/radio/tools/check-codeplug.py codeplug.json
```

It prints `good`, or each problem with where it is. A website can use the schema files directly with any JSON Schema 2020-12 validator: load both, as `codeplug-2.json` refers to `dmr-1.json` by its `$id`.
