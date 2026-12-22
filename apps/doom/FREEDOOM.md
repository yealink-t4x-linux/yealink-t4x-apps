# Freedoom Phase 1

The game that comes with the app: Freedoom Phase 1, from the Freedoom project's 0.13.0 release, byte for byte. The app ships it gzipped because the phone's `/data` is smaller than the WAD, and unpacks it into `TMPDIR` on the first play.

| File | Size | SHA-256 |
|---|---|---|
| `freedoom1.wad` | 28,795,076 bytes | `7323bcc168c5a45ff10749b339960e98314740a734c30d4b9f3337001f9e703d` |
| `freedoom1.wad.gz` | 10,278,523 bytes | `9a718c51ba153c8da335f7647f4c324c6d5a7e51a22a28518d49bf03d0c9be5c` |

It is from <https://github.com/freedoom/freedoom/releases/tag/v0.13.0>, asset `freedoom-0.13.0.zip`, file `freedoom1.wad`. The gzip was made with `gzip -9 -n` and holds the WAD unchanged; unpacking it gives the first checksum.

Licence: BSD-3-Clause. `COPYING.freedoom.txt` and `CREDITS.freedoom.txt` travel with the app.
