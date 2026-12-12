#!/bin/sh
# SM3DL-nx: builds sm3dl.nro in devkitPro's devkitA64 Docker image (tools/switch/nxbuild.py, the same build
# make_sd.py runs). Run from the folder holding gen/ (tools/gen/generate.py output). Output: build/nx/nxout/sm3dl.nro
# Puts build/nx/shaders.pack and build/nx/fs.bin inside when they are there (made from game data, never committed);
# build/nx/personal_icon.jpg, when there, is the homebrew menu's icon.
set -e
W=$(pwd)
R=$(cd "$(dirname "$0")/../.." && pwd)
B=$W/build/nx
ROMFS=${MSR_ROMFS:-$W/extract/romfs.bin}
[ -f "$ROMFS" ] || { echo "Supply the extracted romfs.bin with MSR_ROMFS" >&2; exit 1; }
mkdir -p "$B"
EXTRA=""
[ -f "$B/shaders.pack" ] && EXTRA="$EXTRA --pack /w/shaders.pack"
[ -f "$B/fs.bin" ] && EXTRA="$EXTRA --fsrec /w/fs.bin"
docker run --rm -v "$R":/s:ro -v "$W/gen":/g:ro -v "$B":/w -v "$ROMFS":/romfs.bin:ro devkitpro/devkita64 \
  python3 /s/tools/switch/nxbuild.py --repo /s --gen /g --out /w --romfs /romfs.bin --jobs "${NXJOBS:-7}" $EXTRA
echo RUNTIME-OK
