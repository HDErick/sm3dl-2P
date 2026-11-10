#!/bin/sh
# glitch.sh <label> [settings.ini]: into World 1-1, 14 screenshots 1.5 s apart through the course
# entry, then quits with L + R + plus + minus.
R=$(cd "$(dirname "$0")" && pwd); . "$R/common.sh"
LABEL=$1; OUT=$W/runs/$LABEL; mkdir -p "$OUT"
[ -n "$2" ] && ftp put "$2" /switch/sm3dl/settings.ini
close_title
sb "press R" "sleep 0.5" "click A" "sleep 2.5" "click A" "sleep 5" "release R" "sleep 2" "click Y" "sleep 3"
"$NXL" -a "$SWITCH_IP" -p sm3dl/sm3dl.nro "$W/build/nx/nxout/sm3dl.nro" 2>&1 | tail -1
sb "sleep 12"
n=0; while [ $n -lt 30 ]; do sb "click A" "sleep 2"; n=$((n + 1)); done
sb "click A" "sleep 5" "setStick LEFT 0x7FFF 0x0" "sleep 2.5" "setStick LEFT 0x0 0x0" "click A" "sleep 1"
k=0; while [ $k -lt 14 ]; do sb shot "$OUT/g$k.jpg"; sb "sleep 1.2"; k=$((k + 1)); done
sb "press L" "press R" "press PLUS" "press MINUS" "sleep 1.5" "release L" "release R" "release PLUS" "release MINUS" "sleep 6"
close_title
