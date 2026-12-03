#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The app end to end in the simulator: the test DMR master (tools/dmrmaster)
# and the test M17 reflector (tools/m17refl) on this PC, a stand-in DVstick
# (fakeambe.py) plugged in, and a code plug that points at the master. Each
# tests/net/*.script runs on its own; a script whose first line is
# "# model: t46s" runs as a T46S. Scripts reach the master with
# "run $MASTER ..." and the reflector with "run $M17 ...", which plays
# $SPEECH (Codec2's own test speech) and logs to $M17LOG. A script whose second line is
# "# codeplug: bad" starts from a code plug that does not load; one with
# "# codeplug: m17" from codeplug-m17.json, format version 2 with an M17
# section, in M17. Run from the app's folder by make check.
#   net-test.sh BUILD_DIR "SIMULATOR COMMAND"
set -e
O=$1 SIM=$2
MASTERBIN=$(pwd)/$O/host/tools/dmrmaster
M17BIN=$(pwd)/$O/host/tools/m17refl
PORT=$((40000 + $$ % 10000)) CTL=$((50000 + $$ % 10000))
M17PORT=$((30000 + $$ % 10000)) M17CTL=$((20000 + $$ % 10000))
export MASTER="$MASTERBIN ctl -c $CTL"
export M17="$M17BIN ctl -c $M17CTL"
export SPEECH=$(pwd)/$O/codec2-1.2.0/raw/hts1a.raw
export M17LOG=$(pwd)/$O/m17refl.log
export CALLFILE=$(pwd)/$O/call.ambe
# four seconds of AMBE silence for the master to play
python3 -c "import sys; sys.stdout.buffer.write(bytes.fromhex('b9e881526173002a6b') * 200)" > "$CALLFILE"
fail=0
for t in tests/net/*.script; do
    echo "== $t"
    sim=$O/sim
    rm -rf "$sim" && mkdir -p "$sim/apps" "$sim/radio" "$sim/ambe"
    plug=tests/net/codeplug.json
    sed -n '2p' "$t" | grep -q '^# codeplug: m17' && plug=tests/net/codeplug-m17.json
    sed "s/@PORT@/$PORT/; s/@M17PORT@/$M17PORT/" $plug > "$sim/radio/codeplug.json"
    # "# codeplug: bad" on a script's second line: it starts from a code plug that does not load, the good one beside it as .old
    if sed -n '2p' "$t" | grep -q '^# codeplug: bad'; then
        mv "$sim/radio/codeplug.json" "$sim/radio/codeplug.json.old"
        echo '{ "format": "radio-codeplug", "version": 1, "memories": [ cut short' > "$sim/radio/codeplug.json"
    fi
    echo "tx_enabled=1" > "$sim/radio/ui.conf"
    "$MASTERBIN" -p "$PORT" -c "$CTL" > "$O/master.log" 2>&1 & master=$!
    "$M17BIN" -p "$M17PORT" -c "$M17CTL" > "$O/m17refl.log" 2>&1 & refl=$!
    python3 tests/net/fakeambe.py "$sim/ambe" & fake=$!
    i=0; until [ -e "$sim/ambe/ready" ]; do i=$((i + 1)); [ $i -lt 50 ] || { kill $master $refl $fake; exit 1; }; sleep 0.1; done
    sh tests/net/plug.sh "$sim" in
    model=$(sed -n '1s/^# model: //p' "$t")
    extra=""
    [ -n "$model" ] && extra="--model $model"
    r=0
    T48_SYS=$sim/sys T48_DEV=$sim/dev $SIM $extra --app radio --script "$t" 2>"$O/sim.log" || r=$?
    kill $master $refl $fake 2>/dev/null; wait $master $refl $fake 2>/dev/null || true
    grep "radio:\|script\|FAIL" "$O/sim.log" | tail -40 || true
    echo "-- master"; cat "$O/master.log"
    echo "-- reflector"; cat "$O/m17refl.log"
    [ $r = 0 ] || { echo "$t failed: whole log in $O/sim.log"; fail=1; }
done
exit $fail
