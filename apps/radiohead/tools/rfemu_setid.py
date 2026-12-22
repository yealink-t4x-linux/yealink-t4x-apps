#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""rfemu_setid: a RadioFoundry radio's debug link on its serial port (RadioFoundry's debuglink.md 2), for setting
up a radio in DM32EMU before RadioHead links to it. An emulated radio starts with an empty flash: the firmware's six
built-in FM channels and no DMR ID, and without a DMR ID its PPP gives no addresses. This gives it one as its owner
would, on the radiohead: Settings, My radio, DMR ID and name, the digits, OK (written into a new codeplug).

    rfemu_setid.py PORT setid 2345678     the DMR ID, through the radio's own menus (keys sent over the debug link)
    rfemu_setid.py PORT view N            a GET_VIEW section, as text (6: the screen it is on)
    rfemu_setid.py PORT key NAME...       keys: up down left right ok back 0-9

The port is the emulator's terminal (dm32emu --uart-pty prints it). Nothing here is used by the app."""
import os
import struct
import sys
import time
import tty


def crc16(b):
    c = 0xFFFF
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


class Link:
    def __init__(self, port):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)
        os.set_blocking(self.fd, False)
        self.seq = 0

    def req(self, cmd, payload=b"", wait=2.0):
        """one request; the reply's payload, or None"""
        self.seq = (self.seq + 1) & 0xFF
        body = bytes([cmd, self.seq]) + struct.pack("<H", len(payload)) + payload
        os.write(self.fd, b"\xa5\x5a" + body + struct.pack("<H", crc16(body)))
        buf = b""
        end = time.time() + wait
        while time.time() < end:
            try:
                buf += os.read(self.fd, 4096)
            except BlockingIOError:
                time.sleep(0.01)
            i = buf.find(b"\xa5\x5a")
            if i >= 0 and len(buf) >= i + 6:
                n = buf[i + 4] | buf[i + 5] << 8
                if len(buf) >= i + 8 + n:
                    if buf[i + 3] == self.seq:
                        return buf[i + 6:i + 6 + n]
                    buf = buf[i + 8 + n:]
        return None

    def view(self, section):
        r = self.req(0x09, bytes([section]))
        return r[6:].decode(errors="replace") if r and r[0] == 0 else ""

    def screen(self):
        kv = dict(line.split("=", 1) for line in self.view(6).splitlines() if "=" in line)
        return kv.get("ui.screen"), kv.get("ui.toast")

    ACTIONS = {"up": 1, "down": 2, "left": 3, "right": 4, "ok": 5, "back": 6}

    def key(self, name):
        """KEY kind 0, a press of the key that gives the action: tried again while the last one is held (busy)"""
        a = self.ACTIONS[name] if name in self.ACTIONS else 9 + int(name)
        for _ in range(50):
            r = self.req(0x06, bytes([0, a, 0, 0]))
            if r and r[0] == 0:
                time.sleep(0.35)
                return True
            time.sleep(0.1)
        return False


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    link = Link(sys.argv[1])
    cmd = sys.argv[2]
    link.req(0x06, bytes([2]))   # wake: the first key after the backlight went off is dropped
    time.sleep(0.3)
    if cmd == "view":
        print(link.view(int(sys.argv[3])))
    elif cmd == "key":
        for k in sys.argv[3:]:
            link.key(k)
            print(k, "->", link.screen())
    elif cmd == "setid":
        want = sys.argv[3]
        for k in ["back", "back", "back", "ok", "7", "0", "ok"]:   # Home, then the hub, Settings, My radio, DMR ID and name
            link.key(k)
        if link.screen()[0] != "dmr-id":
            sys.exit("not on the DMR ID page: %s" % (link.screen(),))
        for d in want:
            link.key(d)
        link.key("ok")
        screen, toast = link.screen()
        for k in ["back", "back", "back", "back"]:
            link.key(k)
        print(toast)
        return 0 if toast == "DMR ID saved" else 1
    else:
        sys.exit(__doc__)
    return 0


if __name__ == "__main__":
    sys.exit(main())
