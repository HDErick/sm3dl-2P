#!/bin/sh
# sound_test.sh <label> [seconds]: records the port's sound output (sound.wav in the run folder)
# while playing the opening, the World 1 map and World 1-1 like play2.sh, then fetches the run.
R=$(cd "$(dirname "$0")" && pwd); . "$R/common.sh"
LABEL=$1; SECS=${2:-150}; OUT=$W/runs/$LABEL; mkdir -p "$OUT"
echo "$SECS" > "$OUT/record_sound.txt"
ftp put "$OUT/record_sound.txt" /switch/sm3dl/record_sound.txt
launch_nro "$W/build/nx/nxout/sm3dl.nro"
sb "sleep 12"
n=0; while [ $n -lt 30 ]; do sb "click A" "sleep 2"; n=$((n + 1)); done
sb "click A" "sleep 10"
sb "setStick LEFT 0x7FFF 0x0"
k=0; while [ $k -lt 25 ]; do sb "click B" "sleep 1.6"; k=$((k + 1)); done
sb "setStick LEFT 0x0 0x0" "sleep 30"
sb shot "$OUT/end.jpg"
close_title
run=$(ftp ls /switch/sm3dl/switchlogs | awk '{print $NF}' | grep run | sort -V | tail -1)
ftp getdir /switch/sm3dl/switchlogs/$run "$OUT"
echo "$run -> $OUT"
