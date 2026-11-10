#!/bin/sh
# SM3DL-nx: builds sm3dl.nro in devkitPro's devkitA64 Docker image.
# Run from the folder holding gen/ (tools/gen/generate.py output). Output: build/nx/nxout/sm3dl.nro
# Steps: game units (only changed ones), the renderer's shaders (uam), runtime and link.
set -e
W=$(pwd)
R=$(cd "$(dirname "$0")/../.." && pwd)
B=$W/build/nx
mkdir -p "$B/nxobj" "$B/nxout"
IMG=devkitpro/devkita64
RUN="docker run --rm -e NXJOBS=${NXJOBS:-7} -v $B:/w -v $W/gen:/w/gen:ro -v $R/runtime:/r:ro -v $R/tools/switch:/t:ro $IMG"
echo "[1/3] game units"
$RUN bash /t/nxgen.sh | grep -c built || true
echo "[2/3] shaders"
$RUN python3 /t/mkshaders.py /r /w
echo "[3/3] runtime and link"
$RUN bash /t/nxbuild.sh link 2>&1 | grep -v "^$" | tail -5
