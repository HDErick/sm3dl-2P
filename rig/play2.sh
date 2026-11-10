#!/bin/sh
# play2.sh <label>: like play_test.sh, then a longer run through World 1-1: right with jumps,
# screenshots every few seconds, then the logs.
R=$(cd "$(dirname "$0")" && pwd); . "$R/common.sh"
LABEL=$1; OUT=$W/runs/$LABEL; mkdir -p "$OUT"
close_title
sb "press R" "sleep 0.5" "click A" "sleep 2.5" "click A" "sleep 5" "release R" "sleep 2" "click Y" "sleep 3"
"$NXL" -a "$SWITCH_IP" -p sm3dl/sm3dl.nro "$W/build/nx/nxout/sm3dl.nro" 2>&1 | tail -1
sb "sleep 12"
n=0; while [ $n -lt 30 ]; do sb "click A" "sleep 2"; n=$((n + 1)); done
sb "click A" "sleep 10"
sb shot "$OUT/c0.jpg"
sb "setStick LEFT 0x7FFF 0x0"
k=1; while [ $k -le 6 ]; do sb "click B" "sleep 1.6"; sb shot "$OUT/c$k.jpg"; k=$((k + 1)); done
sb "setStick LEFT 0x0 0x7FFF" "sleep 2"
sb shot "$OUT/c7.jpg"
sb "setStick LEFT 0x0 0x0" "sleep 1"
close_title
run=$(ftp ls /switch/sm3dl/switchlogs | awk '{print $NF}' | grep run | sort -V | tail -1)
ftp getdir /switch/sm3dl/switchlogs/$run "$OUT"
echo "$run -> $OUT"
