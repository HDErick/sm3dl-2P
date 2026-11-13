#!/bin/sh
# SM3DL-nx: builds the PC probe (Linux) from ../gen into ../build/probe/sm3dl_probe.
# Run tools/gen/generate.py first. Usage: tools/build_probe.sh [jobs]
set -e
R=$(cd "$(dirname "$0")/.." && pwd)
W=$(dirname "$R")
J=${1:-$(nproc)}
B=$W/build/probe
mkdir -p "$B/obj"
RT="cpu/dispatch.c os/log.c os/mem.c os/svc.c os/kernel.c os/boot.c os/hle_apt.c os/hle_hid_gsp.c
    os/hle_fs_cfg.c os/hle_cecd.c os/file_cache.c os/sched.c os/hle_dsp.c os/dsp_audio.c gpu/pica_cmd.c gpu/pica_shader.c gpu/texpack.c
    gpu/sw_raster.c gpu/sw_light.c gpu/frame_plan.c gpu/capture.c gpu/eye_reuse.c gpu/interp.c probe/main_probe.c"
{
  echo "CFLAGS = -O2 -w -fno-strict-aliasing -ffp-contract=off -DMSR_TRACE -I$R/runtime/cpu -I$R/runtime/os -I$R/runtime/gpu"
  echo "HDR = \$(wildcard $R/runtime/cpu/*.h)"
  objs=""
  for f in "$W"/gen/unit_*.c "$W"/gen/table.c; do
    o=$B/obj/gen_$(basename "$f" .c).o; objs="$objs $o"
    printf '%s: %s $(HDR)\n\tgcc $(CFLAGS) -c $< -o $@\n' "$o" "$f"
  done
  for f in $RT; do
    o=$B/obj/rt_$(echo "$f" | tr / _ | sed 's/\.c$//').o; objs="$objs $o"
    printf '%s: %s $(wildcard %s/runtime/*/*.h)\n\tgcc $(CFLAGS) -c $< -o $@\n' "$o" "$R/runtime/$f" "$R"
  done
  echo "$B/sm3dl_probe:$objs"
  printf '\tgcc -o $@ $^ -lm -pthread\n'
} > "$B/Makefile"
make -s -f "$B/Makefile" -j"$J" "$B/sm3dl_probe"
echo "built $B/sm3dl_probe"
