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
# section, in M17; one with "# codeplug: el" from codeplug-el.json (or
# "# codeplug: elproxy", codeplug-el-proxy.json, through elnode's proxy; "# codeplug: elauto", codeplug-el-auto.json,
# a public proxy chosen from idstub.py's stand-in list), in
# EchoLink, with the test EchoLink addressing server and node (tools/elnode),
# reached with "run $EL ...", which logs to $ELLOG; one with "# codeplug: as" from codeplug-as.json, in
# AllStarLink, with the test node and token API (tools/asnode), "run $AS ...", logging to $ASLOG; one with "# codeplug: ysf" from
# codeplug-ysf.json, in YSF, with the test YSF reflector (tools/ysfrefl), "run $YSF ...", logging to $YSFLOG; one with
# "# codeplug: amb" from codeplug-amb.json, the same with the vocoder an AMBEserver (fakeambe.py's, on UDP); one with
# "# codeplug: ds" from codeplug-ds.json, in D-STAR, with the test reflector (tools/dsrefl), "run $DS ...", logging to $DSLOG;
# one with "# codeplug: sdr" from codeplug-sdr.json, an SDR receiver: the UberSDR app's stub receiver, its messages in $SDRLOG;
# one with "# codeplug: mod" from codeplug-mod.json, DMR with no vocoder device;
# one with "# codeplug: codecs" from codeplug-codecs.json, the AMBEserver's with settings.codecs choosing modules;
# one with "# codeplug: rf" from codeplug-rf.json, a RadioFoundry radio on its cable: the stand-in DM-32UV
# (tools/rfradio) plugged in beside the DVstick, reached with "run $RF ...", logging to $RFLOG; one with
# "# codeplug: rfemu", the same code plug with the real firmware's radio instead: a DM-32UV in DM32EMU, its
# cable the terminal RFEMU_PTY names (dm32emu --uart-pty); skipped without it (RADIOFOUNDRY.md, Testing, has the set-up).
# RFEMU_USRP=0 says its firmware was built without USRP (RadioFoundry's default on the DM-32UV), 1 (the default) with.
# Modules: each script runs with the Codec2 module installed beside Radio
# (CODEC2_DIR, the module's folder for this PC), unless a line in its head says
# "# modules: none" (no modules: no M17) or "# modules: fake" (fakecodec/, a
# stand-in codec module offering DMR's AMBE, counting in $FAKECODEC_STATS).
# DMR callers not in the contacts are named by tests/net/idstub.py, a stand-in for dv-lists
# (RADIO_ID_LOOKUP), which logs each request to $IDLOG.
# $SIMLOG is the simulator's log, for a script to look in. Run from the app's folder by make check.
#   net-test.sh BUILD_DIR "SIMULATOR COMMAND" CODEC2_DIR
set -e
O=$1 SIM=$2 CODEC2_DIR=$3
MASTERBIN=$(pwd)/$O/host/tools/dmrmaster
M17BIN=$(pwd)/$O/host/tools/m17refl
ELBIN=$(pwd)/$O/host/tools/elnode
ASBIN=$(pwd)/$O/host/tools/asnode
YSFBIN=$(pwd)/$O/host/tools/ysfrefl
DSBIN=$(pwd)/$O/host/tools/dsrefl
RFBIN=$(pwd)/$O/host/tools/rfradio
PORT=$((40000 + $$ % 10000)) CTL=$((50000 + $$ % 10000))
M17PORT=$((30000 + $$ % 10000)) M17CTL=$((20000 + $$ % 10000))
ELDIR=$((10000 + $$ % 5000)) ELPORT=$((15000 + $$ % 5000 * 2)) ELRTP=$((25000 + $$ % 2500 * 2)) ELCTL=$((60000 + $$ % 5000))
ELPX=$((30000 + $$ % 2500 * 4))
ASPORT=$((41000 + $$ % 3000)) ASAPI=$((44000 + $$ % 3000)) ASCTL=$((47000 + $$ % 3000))
# YSF and the AMBEserver from 5000 to 9499, which nothing above uses
YSFPORT=$((5000 + $$ % 1500)) YSFCTL=$((6500 + $$ % 1500)) AMBEPORT=$((8000 + $$ % 1500))
# D-STAR from 1100 to 4999
DSXPORT=$((1100 + $$ % 1300)) DSDPORT=$((2400 + $$ % 1300)) DSCTL=$((3700 + $$ % 1300))
# the RadioFoundry radio's commands from 9950 to 9999
RFCTL=$((9950 + $$ % 50))
# the SDR receiver from 9500 to 9949
SDRPORT=$((9500 + $$ % 450))
# the DMR ID lookup's stand-in from 65000 to 65499
IDPORT=$((65000 + $$ % 500))
export MASTER="$MASTERBIN ctl -c $CTL"
export M17="$M17BIN ctl -c $M17CTL"
export SPEECH=$(pwd)/$O/codec2-1.2.0/raw/hts1a.raw
export M17LOG=$(pwd)/$O/m17refl.log
export EL="$ELBIN ctl -c $ELCTL"
export ELLOG=$(pwd)/$O/elnode.log
export AS="$ASBIN ctl -c $ASCTL"
export ASLOG=$(pwd)/$O/asnode.log
export YSF="$YSFBIN ctl -c $YSFCTL"
export YSFLOG=$(pwd)/$O/ysfrefl.log
export DS="$DSBIN ctl -c $DSCTL"
export DSLOG=$(pwd)/$O/dsrefl.log
export SDRLOG=$(pwd)/$O/sdr-messages.log
export CALLFILE=$(pwd)/$O/call.ambe
export SIMLOG=$(pwd)/$O/sim.log
export RF="$RFBIN ctl -c $RFCTL"
export RFLOG=$(pwd)/$O/rfradio.log
export FAKECODEC_STATS=$(pwd)/$O/fakecodec.stats
# DMR callers' names from a stand-in for dv-lists (idstub.py), not the real one; its requests in $IDLOG
export IDLOG=$(pwd)/$O/idstub.log
export RADIO_ID_LOOKUP=http://127.0.0.1:$IDPORT/id/
# EchoLink's public proxy list from the same stand-in: a busy one, one not there, and elnode's
export RADIO_EL_PROXIES=http://127.0.0.1:$IDPORT/proxylist.jsp
# four seconds of AMBE silence for the master to play
python3 -c "import sys; sys.stdout.buffer.write(bytes.fromhex('b9e881526173002a6b') * 200)" > "$CALLFILE"
fail=0
for t in tests/net/${ONLY:-*}.script; do   # ONLY=echolink make check-net: that script alone
    echo "== $t"
    sim=$O/sim
    rm -rf "$sim" && mkdir -p "$sim/apps" "$sim/radio" "$sim/ambe"
    plug=tests/net/codeplug.json
    sed -n '2p' "$t" | grep -q '^# codeplug: m17' && plug=tests/net/codeplug-m17.json
    sed -n '2p' "$t" | grep -q '^# codeplug: el$' && plug=tests/net/codeplug-el.json
    sed -n '2p' "$t" | grep -q '^# codeplug: elproxy' && plug=tests/net/codeplug-el-proxy.json
    sed -n '2p' "$t" | grep -q '^# codeplug: elauto$' && plug=tests/net/codeplug-el-auto.json
    sed -n '2p' "$t" | grep -q '^# codeplug: as$' && plug=tests/net/codeplug-as.json
    sed -n '2p' "$t" | grep -q '^# codeplug: ysf$' && plug=tests/net/codeplug-ysf.json
    sed -n '2p' "$t" | grep -q '^# codeplug: amb$' && plug=tests/net/codeplug-amb.json
    sed -n '2p' "$t" | grep -q '^# codeplug: ds$' && plug=tests/net/codeplug-ds.json
    sed -n '2p' "$t" | grep -q '^# codeplug: sdr$' && plug=tests/net/codeplug-sdr.json
    sed -n '2p' "$t" | grep -q '^# codeplug: mod$' && plug=tests/net/codeplug-mod.json
    sed -n '2p' "$t" | grep -q '^# codeplug: codecs$' && plug=tests/net/codeplug-codecs.json
    sed -n '2p' "$t" | grep -q '^# codeplug: zones$' && plug=tests/net/codeplug-zones.json
    rfdev=0
    sed -n '2p' "$t" | grep -q '^# codeplug: rf$' && { plug=tests/net/codeplug-rf.json; rfdev=1; }
    if sed -n '2p' "$t" | grep -q '^# codeplug: rfemu$'; then
        [ -n "$RFEMU_PTY" ] || { echo "skipped: no RFEMU_PTY"; continue; }
        # which firmware it is for: built with USRP (CONFIG_NET_USRP=y), or RadioFoundry's default without
        want=$(sed -n '1,6s/^# rfemu-usrp: //p' "$t")
        [ -z "$want" ] || [ "$want" = "${RFEMU_USRP:-1}" ] || { echo "skipped: for RFEMU_USRP=$want"; continue; }
        plug=tests/net/codeplug-rf.json; rfdev=2
    fi
    # the modules installed beside Radio, in a folder of apps of their own
    mkdir -p "$sim/mods"
    # the module runs as the app does, as its own user: its stats file is made for it
    rm -f "$FAKECODEC_STATS" && : > "$FAKECODEC_STATS" && chmod 666 "$FAKECODEC_STATS"
    mods=$(sed -n '1,4s/^# modules: //p' "$t")
    case "$mods" in
        none) ;;
        fake) cp -r tests/net/fakecodec "$sim/mods/radio.fakecodec" ;;
        *) cp -r "$CODEC2_DIR" "$sim/mods/radio.codec2" ;;
    esac
    simrun=$(echo "$SIM" | sed "s|--apps \([^ ]*\)|--apps \1:$sim/mods|")
    sed "s/@PORT@/$PORT/; s/@M17PORT@/$M17PORT/; s/@ELDIR@/$ELDIR/; s/@ELPORT@/$ELPORT/; s/@ELRTP@/$ELRTP/; s/@ELPX@/$ELPX/; s/@ASPORT@/$ASPORT/g; s/@ASAPI@/$ASAPI/g; s/@YSFPORT@/$YSFPORT/g; s/@AMBEPORT@/$AMBEPORT/g; s/@DSXPORT@/$DSXPORT/g; s/@DSDPORT@/$DSDPORT/g; s/@SDRPORT@/$SDRPORT/g" $plug > "$sim/radio/codeplug.json"
    # "# codeplug: bad" on a script's second line: it starts from a code plug that does not load, the good one beside it as .old
    if sed -n '2p' "$t" | grep -q '^# codeplug: bad'; then
        mv "$sim/radio/codeplug.json" "$sim/radio/codeplug.json.old"
        echo '{ "format": "radio-codeplug", "version": 1, "memories": [ cut short' > "$sim/radio/codeplug.json"
    fi
    echo "tx_enabled=1" > "$sim/radio/ui.conf"
    "$MASTERBIN" -p "$PORT" -c "$CTL" > "$O/master.log" 2>&1 & master=$!
    "$M17BIN" -p "$M17PORT" -c "$M17CTL" > "$O/m17refl.log" 2>&1 & refl=$!
    "$ELBIN" -d "$ELDIR" -p "$ELPORT" -c "$ELCTL" -w passw0rd -s "$ELRTP" -x "$ELPX" > "$ELLOG" 2>&1 & elnode=$!
    "$ASBIN" -p "$ASPORT" -t "$ASAPI" -c "$ASCTL" -w passw0rd > "$ASLOG" 2>&1 & asnode=$!
    "$YSFBIN" -p "$YSFPORT" -c "$YSFCTL" > "$YSFLOG" 2>&1 & ysfrefl=$!
    "$DSBIN" -x "$DSXPORT" -d "$DSDPORT" -c "$DSCTL" > "$DSLOG" 2>&1 & dsrefl=$!
    rm -f "$SDRLOG"
    python3 ../ubersdr/tests/stub.py --port "$SDRPORT" --log "$SDRLOG" > "$O/sdrstub.log" 2>&1 & sdrstub=$!
    rm -f "$IDLOG"
    python3 tests/net/idstub.py "$IDPORT" "$IDLOG" "$ELPX" & idstub=$!
    python3 tests/net/fakeambe.py "$sim/ambe" --udp "$AMBEPORT" & fake=$!
    i=0; until [ -e "$sim/ambe/ready" ]; do i=$((i + 1)); [ $i -lt 50 ] || { kill $master $refl $elnode $asnode $ysfrefl $dsrefl $sdrstub $fake $idstub; exit 1; }; sleep 0.1; done
    sh tests/net/plug.sh "$sim" in
    rfradio=""
    if [ $rfdev = 2 ]; then
        mkdir -p "$sim/rf" && printf '%s' "$RFEMU_PTY" > "$sim/rf/pty"
        sh tests/net/plug.sh "$sim" in "$sim/rf" ttyUSB1 1a86 7523 "USB Serial" ch341 1-2
    fi
    if [ $rfdev = 1 ]; then
        mkdir -p "$sim/rf"
        "$RFBIN" "$sim/rf" -c "$RFCTL" -i 2345678 > "$RFLOG" 2>&1 & rfradio=$!
        i=0; until [ -e "$sim/rf/ready" ]; do i=$((i + 1)); [ $i -lt 50 ] || break; sleep 0.1; done
        sh tests/net/plug.sh "$sim" in "$sim/rf" ttyUSB1 1a86 7523 "USB Serial" ch341 1-2
    fi
    model=$(sed -n '1s/^# model: //p' "$t")
    extra=""
    [ -n "$model" ] && extra="--model $model"
    r=0
    T48_SYS=$sim/sys T48_DEV=$sim/dev $simrun $extra --app radio --script "$t" 2>"$O/sim.log" || r=$?
    kill $master $refl $elnode $asnode $ysfrefl $dsrefl $sdrstub $fake $rfradio $idstub 2>/dev/null; wait $master $refl $elnode $asnode $ysfrefl $dsrefl $sdrstub $fake $rfradio $idstub 2>/dev/null || true
    grep "radio:\|script\|FAIL" "$O/sim.log" | tail -40 || true
    echo "-- master"; cat "$O/master.log"
    echo "-- reflector"; cat "$O/m17refl.log"
    echo "-- echolink"; cat "$ELLOG"
    echo "-- allstar"; cat "$ASLOG"
    echo "-- ysf"; cat "$YSFLOG"
    echo "-- dstar"; cat "$DSLOG"
    [ $rfdev = 1 ] && { echo "-- rfradio"; cat "$RFLOG"; }
    [ $r = 0 ] || { echo "$t failed: whole log in $O/sim.log"; fail=1; }
done
exit $fail
