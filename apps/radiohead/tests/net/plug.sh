#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# A stand-in device going in, in the folders the simulator is pointed at
# (T48_SYS, T48_DEV): sysfs as the kernel lays it out for a USB serial
# adapter, and the device, a stand-in's terminal. By default the DVstick
# (fakeambe.py's): an FTDI FT-X (0403:6015) calling itself DVstick-33, as
# ttyUSB0. With more arguments, another: the RadioFoundry radio's programming
# cable (tools/rfradio's), a CH340 (1a86:7523), as ttyUSB1.
#   plug.sh SIMDIR in|out [PTYDIR TTY VID PID PRODUCT DRIVER BUS]
set -e
S=$1/sys D=$1/dev
PTYDIR=${3:-$1/ambe} TTY=${4:-ttyUSB0} VID=${5:-0403} PID=${6:-6015} PRODUCT=${7:-DVstick-33} DRIVER=${8:-ftdi_sio} BUS=${9:-1-1}
case $2 in
in)
    mkdir -p "$S/class/tty" "$D" "$S/bus/usb-serial/drivers/$DRIVER"
    usb=$S/devices/usb1/$BUS; port=$usb/$BUS:1.0/$TTY
    mkdir -p "$port"
    echo 00 > "$usb/$BUS:1.0/bInterfaceNumber"
    printf '%s\n' "$VID" > "$usb/idVendor"; printf '%s\n' "$PID" > "$usb/idProduct"
    printf 'FTDI\n' > "$usb/manufacturer"; printf '%s\n' "$PRODUCT" > "$usb/product"; printf 'FAKE%s\n' "$PID" > "$usb/serial"
    echo 16 > "$port/latency_timer"
    ln -sfn "$(cd "$S/bus/usb-serial/drivers/$DRIVER" && pwd)" "$port/driver"
    mkdir -p "$S/class/tty/$TTY"
    ln -sfn "$(cd "$port" && pwd)" "$S/class/tty/$TTY/device"
    ln -sfn "$(cat "$PTYDIR/pty")" "$D/$TTY"
    ;;
out)
    rm -rf "$S/class/tty/$TTY" "$D/$TTY"
    ;;
esac
