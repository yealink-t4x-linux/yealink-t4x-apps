#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The stand-in DVstick going in, in the folders the simulator is pointed at
# (T48_SYS, T48_DEV): sysfs as the kernel lays it out for an FTDI FT-X adapter
# (0403:6015) calling itself DVstick-33, and the device, fakeambe.py's terminal.
#   plug.sh SIMDIR in|out
set -e
S=$1/sys D=$1/dev
case $2 in
in)
    mkdir -p "$S/class/tty" "$D" "$S/bus/usb-serial/drivers/ftdi_sio"
    usb=$S/devices/usb1/1-1; port=$usb/1-1:1.0/ttyUSB0
    mkdir -p "$port"
    echo 00 > "$usb/1-1:1.0/bInterfaceNumber"
    printf '0403\n' > "$usb/idVendor"; printf '6015\n' > "$usb/idProduct"
    printf 'FTDI\n' > "$usb/manufacturer"; printf 'DVstick-33\n' > "$usb/product"; printf 'FAKE0001\n' > "$usb/serial"
    echo 16 > "$port/latency_timer"
    ln -sfn "$(cd "$S/bus/usb-serial/drivers/ftdi_sio" && pwd)" "$port/driver"
    mkdir -p "$S/class/tty/ttyUSB0"
    ln -sfn "$(cd "$port" && pwd)" "$S/class/tty/ttyUSB0/device"
    ln -sfn "$(cat "$1/ambe/pty")" "$D/ttyUSB0"
    ;;
out)
    rm -rf "$S/class/tty/ttyUSB0" "$D/ttyUSB0"
    ;;
esac
