#!/bin/sh
# soak.sh <label> <seconds>: into World 1-1, then right with a jump every 1.5 s (B), a screenshot
# every 6 s, then quits and fetches the receipt.
R=$(cd "$(dirname "$0")" && pwd); . "$R/common.sh"
LABEL=$1; SECS=${2:-60}; OUT=$W/runs/$LABEL; mkdir -p "$OUT"
close_title
sb "press R" "sleep 0.5" "click A" "sleep 2.5" "click A" "sleep 5" "release R" "sleep 2" "click Y" "sleep 3"
"$NXL" -a "$SWITCH_IP" -p sm3dl/sm3dl.nro "$W/build/nx/nxout/sm3dl.nro" 2>&1 | tail -1
sb "sleep 12"
n=0; while [ $n -lt 30 ]; do sb "click A" "sleep 2"; n=$((n + 1)); done
sb "click A" "sleep 5" "setStick LEFT 0x7FFF 0x0" "sleep 2.5" "setStick LEFT 0x0 0x0" "click A" "sleep 9"
sb "setStick LEFT 0x7FFF 0x0"
t=0; k=0
while [ $t -lt $SECS ]; do
  sb "click B" "sleep 1.1"; t=$((t + 2))
  if [ $((t % 6)) -eq 0 ]; then sb shot "$OUT/s$k.jpg"; k=$((k + 1)); fi
done
sb "setStick LEFT 0x0 0x0"
sb "press L" "press R" "press PLUS" "press MINUS" "sleep 1.5" "release L" "release R" "release PLUS" "release MINUS" "sleep 6"
close_title
run=$(ftp ls /switch/sm3dl/switchlogs | awk '{print $NF}' | grep run | sort -V | tail -1)
ftp get /switch/sm3dl/switchlogs/$run/receipt.txt "$OUT/receipt.txt"
echo "$run -> $OUT"
