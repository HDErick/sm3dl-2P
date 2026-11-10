#!/bin/sh
# run_test.sh <label> <seconds> [settings.ini]: closes the running title, launches the newest
# build/nx/nxout/sm3dl.nro through hbmenu, presses A through the opening for a while, waits, then
# closes the game (HOME) and downloads the newest switchlogs run into runs/<label>.
R=$(cd "$(dirname "$0")" && pwd); . "$R/common.sh"
LABEL=$1; SECS=${2:-60}; OUT=$W/runs/$LABEL
[ -n "$3" ] && ftp put "$3" /switch/sm3dl/settings.ini
close_title
sb "press R" "sleep 0.5" "click A" "sleep 2.5" "click A" "sleep 5" "release R" "sleep 2" "click Y" "sleep 3"
"$NXL" -a "$SWITCH_IP" -p sm3dl/sm3dl.nro "$W/build/nx/nxout/sm3dl.nro" 2>&1 | tail -1
sb "sleep 12"
n=0; while [ $n -lt 14 ]; do sb "click A" "sleep 3"; n=$((n + 1)); done
sb "sleep $SECS"
mkdir -p "$OUT"; sb shot "$OUT/final.jpg"
close_title
run=$(ftp ls /switch/sm3dl/switchlogs | awk '{print $NF}' | grep run | sort -V | tail -1)
ftp getdir /switch/sm3dl/switchlogs/$run "$OUT"
echo "$run -> $OUT"; ls "$OUT"
