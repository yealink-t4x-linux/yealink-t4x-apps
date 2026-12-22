#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# A stand-in codec module for net-test.sh (../../MODULES.md): offers DMR's
# AMBE, as a software AMBE vocoder someone else wrote would. It "encodes"
# speech to a 9-byte frame that counts up, as fakeambe.py does, and "decodes"
# any frame to 20 ms of a 1 kHz tone. Counts in $FAKECODEC_STATS if set, with
# the settings RadioHead handed it (its manifest's, or the owner's).
import math, os, socket, struct, sys

fd = int(os.environ.get("RADIO_MODULE_FD", "3"))
s = socket.socket(fileno=fd)
TONE = b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 1000 * i / 8000))) for i in range(160))
s.send(b'{"type":"register","protocol":1,"role":"codec","name":"fakecodec","version":"0.0.1",'
       b'"codecs":[{"codec":"dmr-ambe","encode":true,"decode":true}]}')
enc = dec = 0
got = "none"
stats = os.environ.get("FAKECODEC_STATS")
while True:
    try:
        b = s.recv(4096)
    except OSError:
        break
    if not b:
        break
    if b[:1] == b"{":
        import json
        m = json.loads(b)
        if m.get("type") == "settings":
            got = json.dumps(m.get("values"), sort_keys=True, separators=(",", ":"))
            if stats:
                with open(stats, "w") as f:
                    f.write(f"encoded {enc} decoded {dec} settings {got}\n")
        if m.get("type") in ("open", "reset"):
            ok = m.get("codec", "dmr-ambe") == "dmr-ambe"
            s.send(json.dumps({"type": "ack" if ok else "nak", "channel": m["channel"]}).encode())
        continue
    kind, ch, seq = b[0], b[1], b[2:4]
    if kind == 1:
        enc += 1
        s.send(bytes([0x81, ch]) + seq + bytes([0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, enc >> 8 & 0xFF, enc & 0xFF, 0x6B]))
    elif kind == 2:
        dec += 1
        s.send(bytes([0x82, ch]) + seq + TONE)
    if stats and (enc + dec) % 10 == 0:
        with open(stats, "w") as f:
            f.write(f"encoded {enc} decoded {dec} settings {got}\n")
