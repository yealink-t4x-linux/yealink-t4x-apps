#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The app against a stand-in adapter, on this PC: a pseudo-terminal that sends
# back what it is sent (fakeport.py), with sysfs a folder laid out as the
# kernel lays it out (plug.sh). Each tests/loop/*.script runs with the adapter
# plugged in before the app starts. Run from the app's folder by make check.
#   loop-test.sh BUILD_DIR "SIMULATOR COMMAND"
set -e
O=$1 SIM=$2
for t in tests/loop/*.script; do
    echo "== $t"
    rm -rf "$O/sim" && mkdir -p "$O/sim/apps" "$O/sim/port"
    [ -f tests/loopback.conf ] && cp tests/loopback.conf "$O/sim/apps/"
    python3 tests/loop/fakeport.py "$O/sim/port" & fake=$!
    i=0; until [ -e "$O/sim/port/ready" ]; do i=$((i + 1)); [ $i -lt 50 ] || { kill $fake; exit 1; }; sleep 0.1; done
    sh tests/loop/plug.sh in
    r=0
    T48_SYS=$O/sim/sys T48_DEV=$O/sim/dev $SIM --app loopback --script "$t" 2>"$O/sim.log" || r=$?
    kill $fake; wait $fake 2>/dev/null || true
    grep "loopback:\|script\|FAIL\|fail" "$O/sim.log" || true
    [ $r = 0 ] || { echo "$t failed: whole log in $O/sim.log"; exit 1; }
done
