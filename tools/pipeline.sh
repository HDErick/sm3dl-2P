#!/bin/sh
# SM3DL-nx: function discovery, C generation, probe build and one probe run.
# Usage (from the folder holding extract/): sm3dl-nx/tools/pipeline.sh <run name> [seconds] [--skip-find]
set -e
W=$(pwd); R=$W/sm3dl-nx; PY=$W/.venv/bin/python
RUN=$1; SECS=${2:-30}
if [ "$3" != "--skip-find" ]; then
  $PY $R/tools/analyze/find_functions.py extract analysis > analysis/find_report.txt 2>&1
  head -2 analysis/find_report.txt
fi
$PY $R/tools/gen/generate.py extract analysis/functions.csv gen > analysis/gen_report.txt 2>&1
head -3 analysis/gen_report.txt
$R/tools/build_probe.sh 7 2>&1 | grep -v DT_TEXTREL | tail -3
mkdir -p runs/$RUN
MSR_SECONDS=$SECS timeout $((SECS * 4 + 60)) build/probe/sm3dl_probe extract runs/$RUN > runs/$RUN/stdout.txt 2>&1 || echo "probe exit $?"
head -40 runs/$RUN/receipt.txt
