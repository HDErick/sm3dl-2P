#!/bin/sh
# course_cap.sh <label>: into World 1-1, then both sticks pressed (the port's picture capture)
# twice a few seconds apart, then the logs.
R=$(cd "$(dirname "$0")" && pwd); . "$R/common.sh"
LABEL=$1; OUT=$W/runs/$LABEL; mkdir -p "$OUT"
close_title
sb "press R" "sleep 0.5" "click A" "sleep 2.5" "click A" "sleep 5" "release R" "sleep 2" "click Y" "sleep 3"
"$NXL" -a "$SWITCH_IP" -p sm3dl/sm3dl.nro "$W/build/nx/nxout/sm3dl.nro" 2>&1 | tail -1
sb "sleep 12"
n=0; while [ $n -lt 30 ]; do sb "click A" "sleep 2"; n=$((n + 1)); done
sb "click A" "sleep 6" "setStick LEFT 0x7FFF 0x0" "sleep 2.5" "setStick LEFT 0x0 0x0" "click A" "sleep 10"
sb shot "$OUT/k0.jpg"
sb "press LSTICK" "press RSTICK" "sleep 0.3" "release LSTICK" "release RSTICK" "sleep 4"
sb shot "$OUT/k1.jpg"
sb "setStick LEFT 0x7FFF 0x0" "sleep 3" "setStick LEFT 0x0 0x0" "sleep 1"
sb "press LSTICK" "press RSTICK" "sleep 0.3" "release LSTICK" "release RSTICK" "sleep 4"
sb shot "$OUT/k2.jpg"
close_title
run=$(ftp ls /switch/sm3dl/switchlogs | awk '{print $NF}' | grep run | sort -V | tail -1)
ftp getdir /switch/sm3dl/switchlogs/$run "$OUT"
echo "$run -> $OUT"; ls "$OUT"
