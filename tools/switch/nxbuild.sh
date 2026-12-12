#!/bin/bash
# Builds the Switch runtime and links sm3dl.nro (inside the devkitA64 container).
set -e
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
cd /w
mkdir -p nxrt nxout
ROMFS=${MSR_ROMFS:-/w/extract/romfs.bin}
ART_TOOLS=${MSR_ART_TOOLS:-/s/tools}
python3 "$ART_TOOLS/player_picker_art.py" "$ROMFS" nxout/player_picker_art.h
python3 -c 'import sys; from pathlib import Path; sys.path.insert(0, sys.argv[1]); from revive_prompt import write_revive_art; write_revive_art(Path(sys.argv[2]), Path("nxout/revive_prompt_art.h"))' "$ART_TOOLS" "$ROMFS"
ARCH="-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE"
CFLAGS="-O2 $ARCH -ffunction-sections -fdata-sections -fno-strict-aliasing -ffp-contract=off -Wall -Wno-unused -Wno-format-truncation -D__SWITCH__ -I$DEVKITPRO/libnx/include -I/r/cpu -I/r/os -I/r/gpu -Inxout -I$DEVKITPRO/portlibs/switch/include -I$DEVKITPRO/portlibs/switch/include/freetype2"
for f in cpu/dispatch.c os/log.c os/mem.c os/svc.c os/kernel.c os/boot.c os/hle_apt.c os/hle_hid_gsp.c os/hle_fs_cfg.c os/hle_cecd.c os/file_cache.c os/sched.c os/hle_dsp.c os/dsp_audio.c os/audio_stretch.c gpu/pica_cmd.c gpu/pica_shader.c gpu/sw_raster.c gpu/sw_light.c gpu/frame_plan.c gpu/capture.c gpu/vsgen.c gpu/eye_reuse.c gpu/interp.c gpu/texpack.c gpu/dk/dk_pica.c probe/coop_test.c probe/player_picker.c switch/port_menu.c switch/main_nx.c; do
  if [ "$f" = "gpu/dk/dk_pica.c" ] || [ "$f" = "switch/main_nx.c" ]; then while [ ! -f nxout/dk_shaders.h ]; do sleep 1; done; fi
  aarch64-none-elf-gcc $CFLAGS -c /r/$f -o nxrt/$(basename $f .c).o
done
aarch64-none-elf-g++ $CFLAGS -fno-exceptions -fno-rtti -I/r/gpu/dk -c /r/gpu/dk/vram_ref.cpp -o nxrt/vram_ref.o
# the intro (without the runtime's own include folders: os/sched.h hides the system's)
for f in thorhax_intro pl_mpeg_impl; do
  aarch64-none-elf-g++ -O2 $ARCH -ffunction-sections -fdata-sections -Wall -D__SWITCH__ -I$DEVKITPRO/libnx/include -std=c++17 -fno-exceptions -fno-rtti -DTHORHAX_INTRO_DIR='"/r/switch/thorhax_intro"' -c /r/switch/thorhax_intro/$f.cpp -o nxrt/$f.o
done
echo RUNTIME-OK
if [ "$1" = "link" ]; then
  # the shader pack (made from game data, never committed) goes inside sm3dl.nro when there is one
  PACKOBJ=""
  if [ -f shaders.pack ]; then
    printf '.section .rodata.msr_pack,"a"\n.global msr_pack_data\n.global msr_pack_end\n.balign 256\nmsr_pack_data:\n.incbin "/w/shaders.pack"\nmsr_pack_end:\n' > nxout/pack_blob.S
    aarch64-none-elf-gcc $ARCH -c nxout/pack_blob.S -o nxout/pack_blob.o
    PACKOBJ=nxout/pack_blob.o
  fi
  # the fragment configurations the pack was made from, for the start-up self-test (game-derived too)
  if [ -f fs.bin ]; then
    printf '.section .rodata.msr_fsrec,"a"\n.global msr_fsrec_data\n.global msr_fsrec_end\n.balign 16\nmsr_fsrec_data:\n.incbin "/w/fs.bin"\nmsr_fsrec_end:\n' > nxout/fsrec_blob.S
    aarch64-none-elf-gcc $ARCH -c nxout/fsrec_blob.S -o nxout/fsrec_blob.o
    PACKOBJ="$PACKOBJ nxout/fsrec_blob.o"
  fi
  # the shader compiler (tools/switch/uam/build.sh puts libuam.a in the build folder)
  UAMLIB=""
  if [ -f libuam.a ]; then UAMLIB="libuam.a"; fi
  aarch64-none-elf-gcc -specs=$DEVKITPRO/libnx/switch.specs $ARCH -Wl,--gc-sections -o nxout/sm3dl.elf nxrt/*.o nxobj/*.o $PACKOBJ $UAMLIB -L$DEVKITPRO/portlibs/switch/lib -lfreetype -lharfbuzz -lfreetype -lpng -lbz2 -lz -L$DEVKITPRO/libnx/lib -ldeko3d -lnx -lm -lstdc++
  # the name, author and version the homebrew menu shows (the version: the runtime's own MSR_VERSION)
  VER=$(sed -n 's/^#define MSR_VERSION "\(.*\)"$/\1/p' /r/switch/main_nx.c)
  [ -n "$VER" ] || { echo "no MSR_VERSION in main_nx.c" >&2; exit 1; }
  nacptool --create "Super Mario 3D Land NX" "Thorhax" "$VER" nxout/sm3dl.nacp
  # your own icon for your own NRO: build/nx/personal_icon.jpg (256 x 256 JPEG, never in the repository)
  ICON=/r/switch/res/icon.jpg; [ -f /w/personal_icon.jpg ] && ICON=/w/personal_icon.jpg
  elf2nro nxout/sm3dl.elf nxout/sm3dl.nro --nacp=nxout/sm3dl.nacp --icon=$ICON
  ls -la nxout/sm3dl.nro
fi
