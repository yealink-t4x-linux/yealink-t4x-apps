# RadioHead's modules

RadioHead can be extended by [modules](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/docs/app-protocol.md#modules): packages in the app store that name `"module_of": "radiohead"`. The store installs, updates and removes them, and lists them under RadioHead. RadioHead is told where they are in `T48_MODULES` and runs their programs itself, as its own user.

Only one kind exists so far: **codec modules**, vocoders in software. [radiohead.codec2](../radiohead.codec2) is one: Codec2 3200, which M17 needs. This page is everything another one needs. The design behind it is in RADIO-DESIGN.md, under Codec Modules.

## What RadioHead does with a codec module

- **At start** RadioHead reads every installed module's `manifest.json`. A module whose manifest has a `radio` object with `"role": "codec"` is a codec module, offering the codecs listed there.
- **A mode can be used only when something can be its codec.** The mode list still shows the others, as not available and saying why. M17 needs `codec2-3200`, which only a module provides, so without one it says "Needs a Codec2 module". DMR, YSF and D-STAR use AMBE: a vocoder device in the code plug (a DVstick, or an AMBEserver) does every AMBE rate and comes first. Without one, a module offering the mode's codec is used, and the codec names say which modes that brings. The code plug can choose instead, codec by codec (`settings.codecs`, [schema/README.md](schema/README.md)): `device` for the vocoder device only, or a module's `id` for that module only, which the mode then says it needs if it is not installed. A module offering `dmr-ambe` alone makes DMR and YSF available, and leaves D-STAR saying "Needs a vocoder".
- **RadioHead starts the module's program when a mode needs it** and stops it when another mode is chosen. One that fails is shown as failed, any TX through it ends with `vocoder_missing`, and RadioHead starts it again three seconds later.
- The module has RadioHead's permissions and nothing more. It needs none of its own for this: everything comes and goes over its socket.

## The manifest

```json
{
  "id": "radiohead.codec2",
  "name": "Codec2",
  "version": "0.1.0",
  "description": "Codec2 3200 in software, for the RadioHead app",
  "api": 9,
  "exec": "radiohead.codec2",
  "module_of": "radiohead",
  "permissions": [],
  "radio": { "role": "codec", "protocol": 1, "codecs": ["codec2-3200"] }
}
```

| Key | |
|---|---|
| `radio.role` | `codec` |
| `radio.protocol` | the version of this page the module speaks: 1. RadioHead ignores a module of a version it does not speak |
| `radio.codecs` | the codecs it offers, by the names below. RadioHead ignores names it does not know |
| `settings` | optional: the module's own settings, as an app's ([app-protocol.md](https://github.com/yealink-t4x-linux/yealink-t4x-linux/blob/main/docs/app-protocol.md#the-manifest)): a server's address, a licence key. The owner sets them on the phone (Settings, App settings) or the web setup page; firmware before API level 13 does not show them, and the module gets the defaults. RadioHead hands them on in a `settings` message |

## The codecs

Each codec is named for exactly the bits a mode carries, error correction included. All are 8000 samples a second, 16-bit signed, mono, and 20 ms (160 samples) a frame. A frame's bits are packed most significant bit first.

| Codec | Bytes a frame | What it is | Used by |
|---|---|---|---|
| `codec2-3200` | 8 | Codec2 at 3200 bit/s, as M17 carries it | M17 |
| `dmr-ambe` | 9 | AMBE+2 at 2450 bit/s with FEC to 3600 (72 bits), as a DMR voice burst carries each of its three frames | DMR; YSF's V/D mode 2 (RadioHead repacks it) |
| `dstar-ambe` | 9 | AMBE at 2400 bit/s with FEC to 3600 (72 bits), as D-STAR carries it | D-STAR |

## Starting

RadioHead runs the program named by `exec`, in the module's folder, with:

- **a socket on descriptor 3**, also named by `RADIO_MODULE_FD`: a Unix `SOCK_SEQPACKET` socket. Every message is one packet, sent whole and read whole.
- standard input from `/dev/null`. Standard error is RadioHead's, so what the module writes there goes to the app log.
- RadioHead's environment, and nothing else of RadioHead's open.

The module ends when the socket closes: a read of zero bytes, or a failed send. It must not outlive it.

## Messages

A packet whose first byte is `{` is a JSON object. Any other packet is a frame. Unknown JSON types and unknown frame kinds are ignored, so later versions can add to both.

### JSON

| From | Message | |
|---|---|---|
| Module | `register` | first, within 3 seconds of starting: `protocol` (1), `role` (`codec`), `name`, `version`, and `codecs`: what it can do with each, `{"codec": ..., "encode": true, "decode": true}`. Either may be false: a module that only decodes lets RadioHead receive and not transmit |
| RadioHead | `settings` | after the `register`, before any `open`, if the manifest has `settings`: `values`, an object of them by key, each a string (`true` or `false` for a switch). The owner's, or the manifest's default. A change restarts RadioHead, and so the module |
| RadioHead | `open` | `channel` (0 to 7) and `codec`: make that channel a fresh encoder or decoder of the codec. RadioHead uses channel 0 to encode and 1 to decode |
| Module | `ack`, `nak` | the answer to `open` or `reset`, within 1 second, with its `channel`. A `nak` has a `code` and `text`. A `nak` to `open` stops the module |
| RadioHead | `reset` | `channel`: start the channel's state afresh, as between calls. Answered as `open` is |
| RadioHead | `close` | `channel`: no longer needed. No answer |

```json
{"type":"register","protocol":1,"role":"codec","name":"codec2","version":"0.1.0","codecs":[{"codec":"codec2-3200","encode":true,"decode":true}]}
{"type":"settings","values":{"server":"192.0.2.40","loud":"false"}}
{"type":"open","channel":0,"codec":"codec2-3200"}
{"type":"ack","channel":0}
{"type":"nak","channel":1,"code":"unsupported_codec","text":"Only codec2-3200"}
```

### Frames

Four bytes, then the data:

| Byte | |
|---|---|
| 0 | the kind |
| 1 | the channel |
| 2, 3 | a sequence number, little-endian: the answer carries the request's |

| Kind | From | Data |
|---|---|---|
| `0x01` encode | RadioHead | 160 samples, 16-bit little-endian |
| `0x81` encoded | Module | one frame of the codec, or nothing if it could not |
| `0x02` decode | RadioHead | one frame of the codec |
| `0x82` decoded | Module | 160 samples, 16-bit little-endian, or nothing if it could not |

- **Every request is answered, once, in order**, with the same channel and sequence number. RadioHead has up to 8 outstanding on a channel.
- **Answer as fast as you can; a second is the limit.** A frame unanswered for a second means the module has hung, and RadioHead stops it. Keeping up is the module's job: speech is 20 ms a frame, and the phone has one core, shared with RadioHead. On a T48S, Codec2 3200 takes 12.8 ms on average to encode a frame and 10.0 ms to decode one (`tools/c2bench.c`). With RadioHead's own work and a screen to draw, a single answer can take well over 100 ms. RadioHead logs the slowest answer at the end of each transmission.
- **RadioHead stops a module** that misses a time limit, exits, answers something not asked for, out of order or of the wrong size, or sends a message that is not JSON where JSON is expected.

After the encoder opens, RadioHead asks it to encode one frame of silence, and keeps the result for padding a last packet. That frame is the first answer on channel 0.

## Testing a module

`make check` in [apps/radiohead](.) runs the [Codec2 module](../radiohead.codec2) against Codec2 itself, frame for frame (`tests/test_vmod.c`). It also runs the whole app in the simulator with it installed, and with a [stand-in that offers DMR's AMBE](tests/net/fakecodec/fakecodec.py), written in a few lines of Python. That stand-in is the shortest example of a module there is.
