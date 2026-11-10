#!/bin/sh
# play_test.sh <label>: launches the newest NRO, presses A through the opening into the World 1
# map, enters the first course, runs right with jumps, takes screenshots along the way, then closes
# the game and downloads the newest switchlogs run into runs/<label>.
R=$(cd "$(dirname "$0")" && pwd); . "$R/common.sh"
LABEL=$1; OUT=$W/runs/$LABEL; mkdir -p "$OUT"
close_title
sb "press R" "sleep 0.5" "click A" "sleep 2.5" "click A" "sleep 5" "release R" "sleep 2" "click Y" "sleep 3"
"$NXL" -a "$SWITCH_IP" -p sm3dl/sm3dl.nro "$W/build/nx/nxout/sm3dl.nro" 2>&1 | tail -1
sb "sleep 12"
n=0; while [ $n -lt 30 ]; do sb "click A" "sleep 2"; n=$((n + 1)); done
sb shot "$OUT/s1_map.jpg"
sb "click A" "sleep 8"
sb shot "$OUT/s2_course.jpg"
sb "setStick LEFT 0x7FFF 0x0" "sleep 2" "click B" "sleep 1.5" "click B" "sleep 1.5"
sb shot "$OUT/s3_run.jpg"
sb "sleep 2" "click B" "sleep 2"
sb shot "$OUT/s4_run.jpg"
sb "setStick LEFT 0x0 0x0" "sleep 1"
close_title
run=$(ftp ls /switch/sm3dl/switchlogs | awk '{print $NF}' | grep run | sort -V | tail -1)
ftp getdir /switch/sm3dl/switchlogs/$run "$OUT"
echo "$run -> $OUT"
