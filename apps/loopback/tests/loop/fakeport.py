#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# A stand-in for a USB serial adapter with TX joined to RX, for loop-test.sh: a
# pseudo-terminal whose terminal end is named in DIR/pty, and whatever is
# written to it sent straight back. While DIR/mute is there nothing comes back
# (a broken loop); while DIR/garble is there each byte comes back changed
# (noise). SIGUSR1 swaps in a new terminal, as an adapter put back is a new
# device (plug.sh out sends it), and DIR/ready says it is there. Runs until killed.
#   fakeport.py DIR
import os, select, signal, sys, time

d = sys.argv[1]
m = None
fresh = True


def swap(*_):
    global fresh
    fresh = True


signal.signal(signal.SIGUSR1, swap)
with open(os.path.join(d, "pid"), "w") as f:
    f.write(str(os.getpid()))
while True:
    if fresh:
        fresh = False
        if m is not None:
            os.close(m)
        m, s = os.openpty()
        with open(os.path.join(d, "pty"), "w") as f:
            f.write(os.ttyname(s))
        os.close(s)   # the shell opens it; with nobody on it a read of m fails, which is fine
        with open(os.path.join(d, "ready"), "w"):
            pass
    try:
        r, _, _ = select.select([m], [], [], 0.05)
    except InterruptedError:
        continue
    if not r:
        continue
    try:
        data = os.read(m, 4096)
    except OSError:
        time.sleep(0.02)   # nobody has the terminal end open: it reads as an error, again at once
        continue
    if os.path.exists(os.path.join(d, "mute")):
        continue
    if os.path.exists(os.path.join(d, "garble")):
        data = bytes(b ^ 1 for b in data)
    os.write(m, data)
