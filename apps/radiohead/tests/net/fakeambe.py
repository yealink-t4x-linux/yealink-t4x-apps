#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# A stand-in DVstick-33 for net-test.sh: a pseudo-terminal that answers the
# DVSI packet protocol as an AMBE-3003 does (reset, product, version, rate,
# init, with parity), "encodes" speech to a 9-byte frame that counts up, and
# "decodes" any frame to 20 ms of a 1 kHz tone. Its terminal is named in
# DIR/pty; DIR/ready says it is there; it notes frames in DIR/stats. While
# DIR/mute exists it answers nothing. Runs until killed. With --udp PORT it is
# also an AMBEserver on 127.0.0.1 PORT, as AMBEserverPP is: an AMBE-3000R (one
# channel, so no channel field) answering each datagram to its sender.
#   fakeambe.py DIR [--udp PORT]
import math, os, select, socket, struct, sys, time

d = sys.argv[1]
m, s = os.openpty()
with open(os.path.join(d, "pty"), "w") as f:
    f.write(os.ttyname(s))
os.close(s)
with open(os.path.join(d, "pid"), "w") as f:
    f.write(str(os.getpid()))
with open(os.path.join(d, "ready"), "w"):
    pass

udp = None
if len(sys.argv) > 3 and sys.argv[2] == "--udp":
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind(("127.0.0.1", int(sys.argv[3])))

TONE = b"".join(struct.pack(">h", int(8000 * math.sin(2 * math.pi * 1000 * i / 8000))) for i in range(160))
enc = dec = 0


def packet(ptype, fields):
    body = bytes([ptype]) + fields + b"\x2f"
    length = len(fields) + 2
    hdr = bytes([0x61, length >> 8, length & 0xFF])
    x = 0
    for b in hdr[1:] + body:
        x ^= b
    return hdr + body + bytes([x])


def answer(p, product=b"AMBE3003"):
    global enc, dec
    ptype, f = p[3], p[4:]
    if len(f) >= 2 and f[-2] == 0x2F:
        f = f[:-2]
    if ptype == 0:
        out = b""
        i = 0
        while i < len(f):
            fid = f[i]; i += 1
            if 0x40 <= fid <= 0x42:
                out += bytes([fid])
            elif fid == 0x33:
                return packet(0, b"\x39")          # reset: ready
            elif fid == 0x30:
                out += b"\x30" + product + b"\x00"
            elif fid == 0x31:
                out += b"\x31V120.FAKE\x00"
            elif fid in (0x09, 0x0B, 0x05, 0x06):
                out += bytes([fid, 0]); i += 1
            elif fid == 0x0A:
                out += bytes([fid, 0]); i += 12
            else:
                break
        return packet(0, out)
    ch = bytes([f[0]]) if f and 0x40 <= f[0] <= 0x42 else b""   # a channel field only if the request had one
    if ptype == 2:                                  # speech in: a frame out
        enc += 1
        frame = bytes([0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, enc >> 8 & 0xFF, enc & 0xFF, 0x6B])
        return packet(1, ch + bytes([0x01, 72]) + frame)
    if ptype == 1:                                  # a frame in: speech out
        dec += 1
        return packet(2, ch + bytes([0x00, 160]) + TONE)
    return b""


buf = b""
last_stats = 0
while True:
    try:
        r, _, _ = select.select([m] + ([udp] if udp else []), [], [], 0.05)
    except InterruptedError:
        continue
    if time.time() - last_stats > 0.5:
        with open(os.path.join(d, "stats"), "w") as f:
            f.write(f"encoded {enc} decoded {dec}\n")
        last_stats = time.time()
    if not r:
        continue
    if udp in r:
        p, peer = udp.recvfrom(2048)
        if len(p) >= 4 and p[0] == 0x61 and len(p) == 4 + (p[1] << 8 | p[2]) and not os.path.exists(os.path.join(d, "mute")):
            a = answer(p, b"AMBE3000R")
            if a:
                time.sleep(0.003)
                udp.sendto(a, peer)
        if m not in r:
            continue
    try:
        buf += os.read(m, 4096)
    except OSError:
        time.sleep(0.02)
        continue
    while True:
        i = buf.find(b"\x61")
        if i < 0:
            buf = b""
            break
        buf = buf[i:]
        if len(buf) < 4:
            break
        n = 4 + (buf[1] << 8 | buf[2])
        if len(buf) < n:
            break
        p, buf = buf[:n], buf[n:]
        if os.path.exists(os.path.join(d, "mute")):
            continue
        a = answer(p)
        if a:
            time.sleep(0.003)                       # the chip takes a moment
            os.write(m, a)
