#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The stand-in adapter going in or coming out, in the folders the simulator is
# pointed at (T48_SYS, T48_DEV, under build/sim): sysfs as the kernel lays it
# out for an FTDI adapter, and the device, which is fakeport.py's terminal.
# Taken out, fakeport.py makes a new terminal for next time.
#   plug.sh in|out
set -e
S=build/sim/sys D=build/sim/dev
case $1 in
in)
    i=0; until [ -e build/sim/port/ready ]; do i=$((i + 1)); [ $i -lt 50 ] || exit 1; sleep 0.1; done
    mkdir -p "$S/class/tty" "$D" "$S/bus/usb-serial/drivers/ftdi_sio"
    usb=$S/devices/usb1/1-1; port=$usb/1-1:1.0/ttyUSB0
    mkdir -p "$port"
    echo 00 > "$usb/1-1:1.0/bInterfaceNumber"
    printf '0403\n' > "$usb/idVendor"; printf '6001\n' > "$usb/idProduct"
    printf 'FTDI\n' > "$usb/manufacturer"; printf 'FT232R USB UART\n' > "$usb/product"; printf 'A10K1234\n' > "$usb/serial"
    echo 16 > "$port/latency_timer"
    ln -sfn "$(cd "$S/bus/usb-serial/drivers/ftdi_sio" && pwd)" "$port/driver"
    mkdir -p "$S/class/tty/ttyUSB0"
    ln -sfn "$(cd "$port" && pwd)" "$S/class/tty/ttyUSB0/device"
    ln -sfn "$(cat build/sim/port/pty)" "$D/ttyUSB0"
    ;;
out)
    rm -rf "$S/class/tty/ttyUSB0" "$D/ttyUSB0"
    # put back, it is a new device: a new terminal
    rm -f build/sim/port/ready
    kill -USR1 "$(cat build/sim/port/pid)"
    ;;
esac
