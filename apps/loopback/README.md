# Serial loopback

A check of a USB serial adapter. Join the adapter's TX to its RX (a wire or a loopback plug), plug it into the phone's USB socket and open the app: it opens the adapter at 9600 baud, sends each key pressed, and shows what comes back.

| | |
|---|---|
| Send | 0 to 9, * and # send that character; OK sends 0123456789 |
| Back | X |

Each byte back is checked against the next one sent. A wrong byte is shown in red and counted under Wrong; a byte not back within a second is counted under Lost. The header's lamp is green while everything sent has come back, and red once anything has not. The counts start again when an adapter is opened.

It opens the first adapter plugged in, and the next one to go in if that one is taken out. The firmware has drivers for FTDI, CH340 and CH341, CP210x, PL2303 and CDC-ACM adapters; the line under the header says which one it has.

`speed` (App settings, Speed) is the baud rate: 1200, 2400, 4800, 9600, 19200, 38400, 57600 or 115200; anything else is 9600. Always 8 bits, no parity, one stop bit, no flow control.

It needs firmware with serial ports for apps (API level 8) and asks for the `serial` permission. It fetches nothing from the network.

![sent and back](screenshots/loop.png)
![a lost byte and a wrong one](screenshots/errors.png)
![no adapter](screenshots/none.png)

Tried on a T48S on 2026-11-30, installed, with an FTDI FT232R (0403:6001) looped back: every byte came back, 20 to 40 ms after the key, and taking the adapter out and putting it back closed and opened it again.

## How it is made

libt48, API level 8: `t48_ports()` lists the adapters, `t48_port_open()` asks the shell for one (the ports are root's on the phone, so the shell opens it and passes it over), and the app sets the speed with termios and reads it from `t48_poll()` with `t48_watch_fd()`.

## Tests

`make check` runs `tests/smoke.script` and `tests/theme.script` with no adapter, then `tests/loop/loop.script` against a stand-in adapter: `tests/loop/fakeport.py` is a pseudo-terminal that sends back what it is sent, or nothing, or each byte changed, and `tests/loop/plug.sh` lays out sysfs as the kernel does for an FTDI adapter going in and coming out.
