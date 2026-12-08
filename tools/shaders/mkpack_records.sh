#!/bin/bash
# SM3DL-nx: build/nx/shaders.pack from fragment configuration records (fs_new.bin from the Switch's
# run folders, or MSR_FS_DUMP from the probe; concatenated) and a folder of vertex shaders (vs_*.dksh
# from the Switch's shader cache). The fragment shaders are made from the current pica_fsh.glsl
# (fsgen.py) and compiled with devkitPro's uam in the devkitA64 Docker image. Run from the folder
# holding build/. The pack is made from game data: never committed.
# Usage: mkpack_records.sh <records.bin> <dir with vs_*.dksh or v5_*.dksh>
set -e
W=$(pwd)
R=$(cd "$(dirname "$0")/../.." && pwd)
G=$W/build/packgen; rm -rf $G; mkdir -p $G/glsl $G/out
python3 $R/tools/shaders/fsgen.py "$1" $R/runtime/gpu/dk/pica_fsh.glsl $G/glsl
docker run --rm -v $G:/g devkitpro/devkita64 sh -c 'cd /g/glsl && for f in fs_*.glsl; do k=${f#fs_}; k=${k%.glsl}; /opt/devkitpro/tools/bin/uam -s frag -o /g/out/fs_$(echo $k | tr a-f A-F).dksh $f >/dev/null 2>&1 || echo FAIL $f; done'
for f in "$2"/vs_*.dksh; do [ -e "$f" ] && cp "$f" $G/out/; done
# the Switch's cache names vertex shaders v5_<key>.dksh since 1.0.0 (24-bit attributes, position rounded only when asked; v3_ in 0.8.9); the pack calls them vs_
for f in "$2"/v5_*.dksh; do [ -e "$f" ] && cp "$f" $G/out/vs_${f##*/v5_}; done
ls $G/out | sed 's/_.*//' | sort | uniq -c
python3 $R/tools/shaders/mkpack.py $G/out $W/build/nx/shaders.pack
