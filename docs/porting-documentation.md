# SM3DL-nx: how this port was made

The complete record of porting **Super Mario 3D Land** (Nintendo 3DS, USA) to the Nintendo Switch: what was used, how
every part works, how to build it again from nothing, how it was tested, what went wrong and why, and what the work
taught us for the next port.

Covers 2026-11-10 to 2026-11-24, up to version **0.8.2**. Written from the git history, the progress log, the release
notes and the source. Where this document and the source disagree, the source is right.

Contains no game data. Patch addresses and function names refer to the USA executable.

## Contents

1. [At a glance](#1-at-a-glance)
2. [The approach, and why](#2-the-approach-and-why)
3. [Everything that is needed](#3-everything-that-is-needed)
4. [Building it from nothing](#4-building-it-from-nothing)
5. [From ARM code to C](#5-from-arm-code-to-c)
6. [The runtime: a 3DS made of Switch code](#6-the-runtime-a-3ds-made-of-switch-code)
7. [The renderer](#7-the-renderer)
8. [60 pictures a second](#8-60-pictures-a-second)
9. [Single screen and widescreen](#9-single-screen-and-widescreen)
10. [Other features](#10-other-features)
11. [Every change made to the game's own code](#11-every-change-made-to-the-games-own-code)
12. [Performance: what was found and gained](#12-performance-what-was-found-and-gained)
13. [The bugs worth remembering](#13-the-bugs-worth-remembering)
14. [Testing](#14-testing)
15. [Timeline and releases](#15-timeline-and-releases)
16. [How we worked](#16-how-we-worked)
17. [Mistakes and lessons](#17-mistakes-and-lessons)
18. [State, limits and open ideas](#18-state-limits-and-open-ideas)
19. [Using this process for another 3DS game](#19-using-this-process-for-another-3ds-game)
20. [Reference: files, settings, test switches](#20-reference-files-settings-test-switches)
21. [Credits and glossary](#21-credits-and-glossary)

---

## 1. At a glance

| | |
|---|---|
| Game | Super Mario 3D Land, USA cartridge, title `0004000000054000`, product code CTR-P-AREE |
| Kind of port | Static recompilation: the game's ARM code translated to C and compiled for the Switch. Not an emulator |
| Base | [MSR-nx](https://github.com/FurryLilManChild/MSR-nx) (FurryLilManChild, MIT), the Metroid: Samus Returns port |
| Renderer | deko3d |
| Output | One homebrew file, `sm3dl.nro`, about 26.6 MB with the shader pack built in |
| Version | 0.8.2, 133 commits, 11 releases (source only, private repository, all marked pre-release) |
| First commit to 0.8.2 | 2026-11-11 to 2026-11-24 |
| Functions translated | 17,173 (739,229 instructions) |
| Generated C | 14 units, just under 4 million lines (never committed) |
| Hand-written runtime | about 18,000 lines of C and GLSL (without the intro module and its video decoder), much of it from MSR-nx |
| Tools | about 4,600 lines (Python and shell, tests included) |
| Changes to the game's code | 1 replaced instruction, 45 hooks (section 11) |
| Frame rate | The game's own 30, shown at 60 with real rendered in-between pictures |
| Resolution | 1x to 3x of the 3DS's 400x240; 2.5x (1000x600) by default, stepped down automatically if the GPU is full |
| Screen | 16:9, one screen, nothing needs the touch screen except as noted in section 18 |

What works: the whole game as far as tested (every course of Worlds 1 to 8 and Special Worlds 1 to 8 entered and tried,
bosses played), sound, saves, Miis, gyroscope, rumble, HD texture packs, cheats, save backups, HOME menu suspend.
Not confirmed: StreetPass exchange (there is nothing to exchange with), HOME or sleep during the intro video.

---

## 2. The approach, and why

A 3DS game is ARM11 machine code plus calls to the 3DS's system services plus command lists for its PICA200 GPU. A
port has to supply all three on the Switch:

| Layer | 3DS | Here |
|---|---|---|
| CPU | ARM11 (ARMv6K ARM and Thumb, VFPv2) | Translated ahead of time to C, one C function per game function, compiled by GCC for the Switch's Cortex-A57 |
| Memory | Up to 512 MiB address window in use | One block reserved on the Switch; game address `A` is at `g_mem + A` |
| System | Horizon kernel calls and IPC services | Rewritten natively (`runtime/os/`) |
| Sound | DSP firmware | 24 voices and the mixer rewritten natively |
| GPU | PICA200 | Its command lists read on the CPU, its draws and memory operations done with deko3d |
| Screens | 400x240 (two eyes) and 320x240 touch | One 1280x720 picture (the Switch scales it when docked) |

Why not an emulator: direct calls and plain memory accesses cost a fraction of a JIT or an interpreter, so the game's
own code takes about a third of one Switch core. That spare time is what paid for higher resolutions and for drawing
every frame twice.

Why MSR-nx as the base: it already had the generator, the service layer, the native DSP and a deko3d PICA renderer, and
it is MIT licensed. Its design rules were kept:

- game functions are real C functions with real calls and returns;
- game memory is plain memory;
- 3DS services are native code;
- hardware only through a thin layer;
- a call to an address that is not a known function is **fatal at run time**, so missing code is found at once.

What MSR-nx did not have and this project added: a function finder of its own (MSR-nx used another project's function
list for Metroid), the missing ARMv6 instructions, the file cache and system-service behaviour this game needs, the
60 fps in-between pictures, widescreen, single screen for this game, fog, HD textures, motion, rumble, cheats, the
quick-menu style port menu, and the test tools.

---

## 3. Everything that is needed

### Hardware

- A PC with Linux (everything below was done on Debian 13). The probe build takes under 3 minutes on 7 jobs.
- A Switch with Atmosphere and the homebrew menu, for running the port.
- For development: the same Switch on the local network, so tests can be run from the PC.
- A 3DS with GodMode9, for dumping your own cartridge (and, optionally, the Mii data and your Mii).

### Your own game files

| File | From | Needed for |
|---|---|---|
| `Super Mario 3D Land (USA).3ds`, decrypted | GodMode9, "Dump cartridge" then "Decrypt" | everything |
| `CFL_Res.dat` or the RomFS of title `0004009B00010202` | your 3DS's Mii Data system title | Miis (optional) |
| a QR code of your Mii, and the 3DS's Mii QR key | your 3DS | your own Mii on your saves (optional) |
| a Citra/Azahar texture pack | a pack author | HD textures (optional) |

`tools/extract_3ds.py` checks the extracted files against the version the port was made from:

| File | Size | SHA-256 |
|---|---|---|
| `code.bin` (decompressed) | 3,096,576 | `c705711154b1c514d7a0b5d133fabff42834110b198bd4cf86397d0d1c1597e9` |
| `exheader.bin` | 2,048 | `01f86be6de4921dfda7aa74c390ab3243ba981482140bc8efb0c62fc51697b70` |
| `romfs.bin` | 300,437,504 | `5ff40bcfa56d5c0fe6cbfcfaf177aff983959ff987fb770843216fe2b7bb4159` |

Another region's cartridge will not work as it is: every address in section 11 would change.

### Software on the PC

| Tool | Version used | For |
|---|---|---|
| Python | 3.13 | all tools |
| capstone (in a venv) | 5.0.3 | disassembly: function finder and generator |
| unicorn (in the venv) | 2.1.1 | checking translated instructions against an emulator |
| mako, meson (in the venv), ninja, bison, flex | mako 1.4, meson 1.12 | building uam |
| Pillow, numpy | any recent | HD texture converter |
| GCC, make | 14.2 | the PC probe |
| Docker with `devkitpro/devkita64` | latest | the Switch build: devkitA64, libnx, deko3d, uam, nacptool, elf2nro |
| Docker with `devkitpro/devkitarm` | latest | ARM disassembly with objdump |
| uam source | commit `5a5afc2` | the shader compiler that is linked into the NRO |
| FFmpeg | any | unpacking test recordings; making the intro video |
| gdb | any | watchpoints in the probe |
| GitHub CLI `gh` | any | releases |

### Software on the development Switch

- Atmosphere and the homebrew menu, opened over a full 64-bit game (hold R) so there is enough memory.
- **sys-botbase**: button presses, screenshots and the running title's id over the network.
- **An FTP server**: files to and from the SD card.
- **nxlink** (devkitPro) against the homebrew menu's network loader: starting a fresh build.

### Work folder

The repository sits inside a work folder that holds everything that must never be committed:

```
work folder/
  sm3dl-nx/          the repository
  assets/            the cartridge dump
  extract/           code.bin, exheader.bin, icon.bin, layout.json, romfs.bin (and the Mii archive)
  analysis/          the function list and reports
  gen/               the generated C
  build/probe/       the PC probe
  build/nx/          the Switch build: nxobj/, nxout/, libuam.a, shaders.pack, personal_icon.jpg
  .venv/             Python with capstone, unicorn, mako, meson
  captures/          two-frame captures for the replay tests
  shader_records/    fragment and vertex configurations for the shader pack
  test_tools/        local test scripts
  test_saves/        saves used for testing
  texture-pack/      the HD pack as downloaded; texpack_out/ holds the converted one
  runs/              output of every probe and console run
```

---

## 4. Building it from nothing

All commands run **from the work folder**, not from the repository. (Running `build_nro.sh` inside the repository fails
at the link and leaves stray `build/` and `gen/` folders there.)

```sh
# 0. Python environment
python3 -m venv .venv
.venv/bin/pip install capstone==5.0.3 unicorn mako meson
# Pillow and numpy as well, for the HD texture converter

# 1. Extract and check the dump
python3 sm3dl-nx/tools/extract_3ds.py "assets/Super Mario 3D Land USA.3ds" extract

# 2. Find the functions (about 36 seconds)
.venv/bin/python sm3dl-nx/tools/analyze/find_functions.py extract analysis

# 3. Translate the game to C
.venv/bin/python sm3dl-nx/tools/gen/generate.py extract analysis/functions.csv gen

# 4. Optional: check every distinct instruction shape against Unicorn
#    (tools/gen/test_insns.py)

# 5. The PC probe: the whole game on Linux with a software renderer
sm3dl-nx/tools/build_probe.sh 7
mkdir -p runs/first && MSR_SECONDS=60 build/probe/sm3dl_probe extract runs/first
#    or steps 2, 3 and 5 together:  sm3dl-nx/tools/pipeline.sh first 60

# 6. Once: uam for the Switch (the on-console shader compiler) -> build/nx/libuam.a
bash sm3dl-nx/tools/switch/uam/build.sh build/nx

# 7. The Switch build -> build/nx/nxout/sm3dl.nro
#    (the first run compiles all the game units; later runs only the changed ones)
sh sm3dl-nx/tools/switch/build_nro.sh

# 8. Optional: the shader pack, then step 7 again so it is linked in
bash sm3dl-nx/tools/shaders/mkpack_records.sh shader_records/fs_all.bin shader_records/vs_dksh

# 9. Optional extras
python3 sm3dl-nx/tools/mii_romfs.py CFL_Res.dat sys_0004009B00010202.romfs
python3 sm3dl-nx/tools/mii_qr.py <key> <photo or bytes of the QR code> mii.cfsd
python3 sm3dl-nx/tools/texpack.py "<pack>/load/textures/0004000000054000" sm3dl_textures.pak --max 1024
```

**After every Switch build, check the NRO's time and the build's output for `error`.** `build_nro.sh` pipes the compile
through `tail`, so a compile error can go by and leave the previous NRO in place (this happened; section 17).

`build_nro.sh` does three things in the devkitA64 container:

1. `nxgen.sh` compiles the generated units (`-O2 -march=armv8-a+crc+crypto -mtune=cortex-a57 -ffp-contract=off
   -fno-strict-aliasing`). `-ffp-contract=off` matters: fused multiply-adds would change the game's float results.
2. `mkshaders.py` compiles the renderer's own GLSL with uam into `dk_shaders.h`.
3. `nxbuild.sh link` compiles the runtime and the intro, links with the shader pack (`.incbin`), `libuam.a`, FreeType,
   deko3d and libnx, and makes the NRO. The homebrew menu's name ("Super Mario 3D Land NX") and author ("Thorhax") are
   in that script; the version is read from `MSR_VERSION` in `runtime/switch/main_nx.c`. `build/nx/personal_icon.jpg`
   (256x256) replaces the neutral icon if present.

uam is not deterministic for three compute kernels (`vram_store`, `vram_transfer`, `vram_transfer_img`): two builds of
the same source differ in a few bytes there, plus the build ID.

### On the SD card

```
sdmc:/switch/sm3dl/
  sm3dl.nro
  code.bin  exheader.bin  icon.bin  romfs.bin
  sys_0004009B00010202.romfs    (optional, Miis)
  mii.cfsd                      (optional, your Mii)
  sm3dl_textures.pak            (optional, HD textures)
made by the port:
  settings.ini  shadercache4/  switchlogs/runNNN/
  save/  save_backups/  save_ext7/  save_cec/  3ds_sd/
```

Start it from a homebrew menu opened over a full game (hold R). It needs a 512 MiB window inside that game's address
space, reserved first thing in `main()`; some games have no room for it, and the port says so.

---

## 5. From ARM code to C

### What is in the executable

Text at `0x00100000` (2,758,524 bytes), read-only data at `0x003A2000` (257,616), data at `0x003E1000` (76,244), bss
251,524 bytes, stack `0x20000`. No CRO modules, so one executable is the whole program. 99% ARM, little Thumb.

### Finding the functions (`tools/analyze/find_functions.py`)

Recursive descent from several kinds of starting points, in order of trust:

1. the entry point, and the constructor table (616 self-relative entries at `0x3A0DDC`);
2. targets of direct calls in code already found;
3. literal-pool words and pc-relative addresses pointing into text;
4. words in data pointing into text (vtables, tables);
5. prologues in the gaps nothing else reached.

Candidates must decode as a plausible function. Things that went wrong and the rules that came out of it:

- A pointer's bit 0 says Thumb, but a direct call's mode wins over it.
- Thumb candidates with Thumb-2-only instructions are rejected (the ARM11 is ARMv6K).
- On an ARM/Thumb conflict found through a pointer, the Thumb side is dropped, because the game is 99% ARM. The
  symmetric rule had dropped real functions (`0x2B061C`, `0x178860`).
- A pointed-to start with a prologue is kept even inside another function.

Result: 17,173 functions. 186,222 bytes of text stay uncovered in 10,197 runs (only 467 of them 64 bytes or more),
mostly small; some of it could still be code. A call to a missing function would stop the game, and no tested course
has done so.

### Translating (`tools/gen/decode.py`, `emit.py`, `generate.py`)

- Each game function becomes `void F_00123456(Cpu* c)`. Registers are C locals, written back (`SYNC_OUT`) and read again
  around calls. Flags are locals too.
- Direct calls are C calls. Returns are C returns, with the pc checked. Tail calls become calls.
- Indirect calls look up a flat table, one `u32` per halfword of code (5.5 MB). It replaced a binary search and saved 3
  to 10% of the game's time.
- Jump tables are found by their bounds check. Compilers put other work between check and jump, so look far back; `lo`
  tables have n entries and `ls` tables n + 1. 166 tables.
- A Thumb `blx` to a compiler switch helper is a jump table; the bytes after it are data.
- Old-style register calls (`mov lr, pc` / `add lr, pc, #k` then `mov pc, rX`) are calls.
- One float library helper (`0x3A0B68`) returns to one of four slots after its call.

Added for this game: the ARMv6 SIMD and saturating instructions (`usat`, `ssat`, `smlad`, `smuad`, `qadd16`, `uhadd8`,
`uxtab16`, `pkhtb`, `rev16` and relatives). The Q and GE flags are not modelled: the game has no `mrs`, `msr` or `sel`.

126 instructions are left untranslated; they are data decoded as code.

### Checking the translation

- `tools/gen/test_insns.py` runs **every distinct instruction shape** (2,774) with random inputs in C and in Unicorn and
  compares. Capping the samples per kind once hid the one shape that was wrong (a rotated ADR broke 654 address
  calculations in MSR-nx), so nothing is capped. The remaining differences are the unmodelled flags, test addresses that
  wrap or sit at 0, and data decoded as Thumb-2.
- Do not trust capstone's detail fields for ARM: `update_flags` is set for `adc`/`rsc` without S, and `post_index` is
  missing for `ldrd`/`strd`. Read the bits from the encoding.

### Patching the game

`generate.py` has two tables:

- `PATCHES`: an instruction replaced by C lines.
- `PRE_PATCHES`: C lines run **before** an instruction, which is still translated after them.

Both state the mnemonic expected at the address, so a wrong file or address stops the generator. A hook that returns
early needs `SYNC_OUT`: without it a wrapper that tail-calls after restoring `sp` lost control.

---

## 6. The runtime: a 3DS made of Switch code

### Memory (`runtime/os/mem.c`)

On the PC a 4 GiB reservation, on the Switch 512 MiB found with `virtmemFindStack` and filled with `svcMapMemory` as the
game asks for pages. VRAM (6 MiB at `0x1F000000`) lives in Switch GPU memory; the CPU's copy is brought up to date only
when the CPU reads it.

### Threads (`runtime/os/sched.c`)

Every game thread has a real host thread with its own C stack, but **only one runs at a time**, handed over like a baton
at kernel calls. That is what the 3DS does on its application core: the highest-priority ready thread runs until it
blocks. Timers (VBlank, DSP) fire at kernel calls; the DSP timer makes up to 16 missed frames so sound stays at real time.

Switch cores:

| Core | What |
|---|---|
| 0 | main thread: input, port menu, screen output |
| 1 | the game's threads |
| 2 | audio (priority 0x28), in-between pictures and VSync watcher (0x2A), shader compiler (0x2C) |

### Services (`runtime/os/hle_*.c`, `kernel.c`, `svc.c`)

| Service | Notes |
|---|---|
| `srv`, `ndm`, `ptm`, `cfg`, `mic`, `ac`, `err` | as much as the game asks for |
| `APT` | applet stand-ins; library applets answered with a response and "applet closed" |
| `fs` | RomFS, save data, extdata 6 and 7 as folders, another title's content (`sys_<title>.romfs`), ExeFS icon (archive 3), SD card (archive 9 = `3ds_sd/`) |
| `gsp` | GPU command queue, interrupts, framebuffers, VBlank |
| `hid` | buttons, circle pad, touch, accelerometer and gyroscope rings; the gyroscope's calibration must not be zeros |
| `dsp` | component load, pipes, and the native mixer |
| `cecd` | the StreetPass box kept as files, so activation works once; nothing is exchanged |

The RomFS is cached in 256 KB chunks and read ahead completely on a low-priority thread (6.6 s), after which loads read
nothing from the SD card.

### Sound (`dsp_audio.c`, `audio_stretch.c`)

24 voices (PCM8, PCM16, DSP-ADPCM), mixed as 160-sample frames at 32,728 Hz, resampled to audout. `audio_stretch` keeps
the two clocks together.

### Clock

The shared page's date block must be there before the game starts and must hold the 3DS tick rate (268,111,856): the
game divides by it. With `0xFFFFFFFF` every date it made was wrong. On the Switch it gives the console's local time.

### Pacing

The 3DS's 59.83 Hz VBlank drifted against the display's 60 Hz and pictures fell on the refresh every few seconds. The
port owns its vi window, watches the display's VSync event on a thread and moves the VBlank timer toward 3 ms after it
(an eighth of the error each time). Late pictures in 1-1 went from 30 to 48 in 300 down to 0 to 2.

### Receipts (`log.c`)

Every run writes `switchlogs/runNNN/receipt.txt`: a report every 5 seconds (game frames, refreshes, late pictures, time
per platform job, GPU time, sound level, file reads, in-between counters) and every unusual event. Lines go to a queue
and a thread of their own writes them. **This file is the most valuable debugging tool in the project.**

---

## 7. The renderer

`runtime/gpu/pica_cmd.c` reads the command lists, `runtime/gpu/dk/dk_pica.c` draws. `sw_raster.c` / `sw_light.c` are the
reference renderer the probe uses.

- **Vertex shaders.** The game has only 8 vertex shader configurations. Each PICA program is translated to GLSL
  (`tools/shaders/pica2glsl.py`, and the byte-identical C version `vsgen.c` on the console) and compiled with uam. Four
  of them leave an IF block early inside a subroutine; those jumps become flags that guard the rest of each block.
- **Fragment shaders.** `pica_fsh.glsl` does the whole PICA fragment pipeline. For each configuration the structural
  registers become constants and the compiler drops the unused paths. Missing ones are compiled on the console by the
  built-in uam (about 0.6 s, the object unseen meanwhile) and cached in `shadercache4/`.
- **Shader pack.** 465 fragment configurations in two depth variants each, plus 8 vertex shaders (938), linked into the
  NRO. Made from records the console and the probe write (`fs_new.bin`, `MSR_FS_DUMP`). Derived from game data: never
  committed. Changing `pica_fsh.glsl` means rebuilding the pack and moving to a new cache folder name.
- **VRAM operations** (fills, display transfers, texture copies) are compute kernels, checked at start-up on the console
  against the same code on the CPU.
- **Framebuffers in FCRAM.** This game's six framebuffers are outside VRAM, unlike Metroid's; each gets a GPU slot, so
  nothing is read back. That alone took 1-1 from 26 to 58 pictures a second.
- **Resolution scaler.** Render targets and the pictures made from them at 1x to 3x. Half steps internally.
- **Hardware compression** on colour and depth targets: about 10% less GPU time at 3x.
- **Textures** are decoded on the GPU from VRAM, again only when a write overlaps their own bytes; mip chains made by
  blits; optional anisotropic filtering ("Smooth textures").
- **HD textures**: looked up by CityHash64 of the texture's bytes (Citra's original hash), the pack read once at start on
  its own thread into GPU-visible memory.
- **Lighting tables**: each distinct set keeps an image of its own (32 kept) and is bound, not uploaded.
- **Descriptor sets** are kept for good in a hashed table.
- **Fog**: the PICA's distance fog (table, colour, depth direction). Gas mode is not implemented; the game was not seen
  to use it.
- **Immediate mode**: the Mii library draws a face's textures vertex by vertex through registers; that is turned into a
  normal draw from a scratch buffer.
- **Automatic resolution**: every half second, the GPU's busy share decides. Down over 92% (or over 75% with late
  pictures), up only when the measured growth to the next size stays under 85%. A step up undone within 5 s doubles the
  wait before the next.
- **FXAA** at output ("Smooth edges").

Maxwell lessons that cost time (full list in `docs/pitfalls.md`): check `num_gprs` and `per_warp_scratch_sz` of every
compiled shader; avoid dynamically indexed arrays in fragment shaders; uam's integer division can be off by one; set the
scissor before clearing; `OriginLowerLeft` flips the whole window but not 2D blits.

---

## 8. 60 pictures a second

### Why not just run faster

The game moves its world by a fixed step per frame and waits two VBlanks (`F_001CEE48`). At one VBlank it runs at double
speed. True 60 would mean changing every step in the game.

### What is done instead

The top screen's GPU commands of frame B run a second time, with each draw's float uniforms (object, camera and bone
matrices) **halfway between frame A and frame B**. The result is a real rendered picture of real geometry. The game's
logic still runs at 30. Cost: about one refresh (17 ms) of delay and about twice the GPU work.

1. While the game draws, every draw's uniforms and a signature (program, buffers, count, first texture, target) are kept.
2. After B's top-screen transfer, each of B's draws is matched to a draw of A (`match_sets`).
3. The window's commands run again from the saved PICA state with blended uniforms; uploads and writes outside VRAM are
   skipped; the final transfer goes to a slot of its own.
4. The in-between picture is shown for one refresh, then B.

It is drawn on a thread of its own on core 2. The game's GPU commands wait for it only if it is still drawing.

### The rules that make it look right

Blending two matrices is easy. Knowing *which* values to blend, and *with what*, was the longest work of the project.
Each rule below exists because something visibly broke without it:

| Rule | What broke without it |
|---|---|
| Draws without depth test after the last world-camera draw (the interface) stay as in B | the timer showed half of two digits |
| Denormal floats (integers in disguise) stay as in B | a light's kind went from 1 to 1.4e-45 |
| A frame in which too little matches (a scene change) gets no in-between picture | mixtures of two scenes |
| A draw takes its **nearest** same-signature partner, with conflicts resolved | new objects took a neighbour's partner and appeared halfway between two places |
| Only constants the draw's shader **really reads** count; found by running the shader on up to 8 of its vertices | leftovers of other objects in the matrix table made scenery look "too different" and left it at 30 |
| Constants must have been written in this frame's window | last frame's firefly positions blocked all of World 2-2 |
| Rotations from 15 degrees are blended as rotations, past 140 degrees B's stays | coins spun at 30, butterflies collapsed |
| A rotation with a size per axis is recognised by its columns | the piranha plant's shadow shrank for one picture |
| Small values that step by whole 1/16 or 1/3 are a sprite sheet's cells and stay | castle flames became squares of four cells' corners |
| A texture shift that starts over after any whole number (any scale), or a half, goes on through the wrap | the waterfall flashed every 2 seconds |
| A particle whose place jumps 60 or more stays, unless it went the way its speed points | flames halfway between two torches; foam stepping at 30 |
| Particle batches: whole-slot shifts found, batches paired by their place, size changes allowed | dust and smoke smeared |
| Another mesh or texture in the same place is the same object | the plant opening its mouth stepped |
| Rotated, sheared shadow volumes are kept out of the particle rule | shadows shimmered |
| Each top framebuffer has its own in-between slot | pictures made but never shown in some rhythms |
| In-between pictures are left out while the game's core is over 95% busy for a second | the sound slowed down |

### How it was verified

By eye alone this is nearly impossible. What worked:

- **Bursts** of 24 consecutive output pictures, with the difference between neighbours computed: even numbers are smooth
  motion, a pattern like 6, 0.5, 6, 0.5 means half the pictures stand still.
- **Outcome counters** in the receipt (blended / mostly unpaired / equal to their frame).
- **Frame captures** of two consecutive frames, replayed on the PC with the in-between picture and every draw's partner.
- **Live PC runs** scored by how much of each in-between picture lies outside what its two frames span.
- **A flash catcher** on the console that keeps the last 24 pictures and saves them when one differs from both neighbours.

---

## 9. Single screen and widescreen

The goal: **the port should never need the second screen.**

### Single screen (`runtime/switch/main_nx.c`)

The bottom screen is still drawn by the game; `bottom_kind()` looks at a few of its pixels to tell what it shows, and
the port decides what to do:

| Bottom screen | On the one screen |
|---|---|
| Course HUD | course name, star medals, lives and item box cut out and drawn over the top picture |
| File select, dialogs, pause menu, a file's screen, copy list | shown by itself, fading in over the dimmed picture |
| World map | nothing; the map is told so that the click and the tabs below work |
| anything else | the pointer (right stick held in), ZL touches |

Touch-only functions were searched for systematically (the game's layout files, its own texts, and every screen tried
with every button). Each got a button:

| Touch-only in the original | Here |
|---|---|
| Stored item | minus tap (Switch scheme) or ZR (3DS scheme) |
| Mario/Luigi button on the World map | left stick click |
| World tabs | L / R on the World map |
| A file's options, Copy, Erase | left stick click, X, Y on the file select (the game still asks) |
| Photo album, Save to SD Card | left stick click (saved to `3ds_sd/DCIM/`) |
| Camera arrows | right stick |
| 3D mode buttons | left out (no 3D screen) |

Recognising a screen by its colours needs care. The course bar has a different colour in every world, so a test that
knew only World 1's green hid the item box everywhere else; the final tests use shapes and contrasts (the item box's
ring, the tab pointers) and were run against about 1,000 kept pictures.

### Widescreen

The output is 16:9 (the 3DS's top screen is 5:3), so everything is 16/15 wider.

1. The game's **own world camera** is widened before its matrices are built (`0x2DC68C`), so the game really draws and
   culls the wider view. Squeezing in the shader alone left objects popping at the edges (the title screen's birds).
2. World draws are told apart by their projection in vertex constant c87; all other top draws are squeezed by 15/16.
3. 2D pictures reaching both edges (fades, wipes, backdrops) are not squeezed.
4. The corner HUD is moved to the real corners, by groups of touching pieces so nothing splits.
5. Narrow cameras with few draws (the map's item in its ring) follow their HUD group. This rule must be limited to
   cameras with 12 or fewer draws; without that limit the zoomed binoculars ran at 14 pictures a second.
6. In-between pictures place each draw exactly as its frame did.

---

## 10. Other features

- **Camera**: the right stick adds to the game's own sideways turn (an analog D-pad, held to its 30 degrees) and raises or lowers the
  camera around Mario by up to 40 degrees. Let go, and the game's view comes back. A fixed free angle was tried first
  and turned Mario out of the picture.
- **Control schemes**: Nintendo Switch (default) or 3DS original with full remapping.
- **Motion**: Switch sensors as 3DS gyroscope and accelerometer, three sensitivities, a 2 degrees/second dead zone.
- **Rumble**: hooked to the game's sound effects by name.
- **Cheats**: lives, coins, moon jump, item box, through the game's own records, with every pointer checked first.
- **Save safety**: a copy at every start (last five kept), restore from the port menu.
- **Miis**: with the user's own Mii Data archive; their own Mii from its QR code.
- **Port menu** (hold minus): a see-through window in the Switch's font, in the style of the author's other ports.
- **Album**: both sticks pressed in saves the picture without counter or menu.
- **Intro** (`runtime/switch/thorhax_intro/`): the author's intro video (MPEG-1, pl_mpeg) at startup while the port
  loads behind it. The first 3 seconds cannot be skipped. One window and one libnx audout session mean the deko3d
  swapchain is made and audout opened only afterwards, input is ignored until all buttons are up, and the game is held
  just before its first picture or sound so its logo and jingle are not missed. `stretch_start_near` starts the sound
  next to the writer (the game had mixed 38,240 silent samples meanwhile, more than the ring).

---

## 11. Every change made to the game's own code

All in `tools/gen/generate.py`. Everything else is the game's code, translated unchanged.

| Address | What it does |
|---|---|
| `101D48` | (replaced instruction) the resident heap is 8 MB, a margin; the 3DS has 3.3 MB |
| `10D298` | Mii setup returns the game's own "cannot" result when there is no Mii archive |
| `35CC3C` | the "no Mii characters" dialog is skipped |
| `264D18` | a save file with a creation date is not "New Game" |
| `264BDC` | a saved file without an owner Mii takes the user's own |
| `2B68B0` | a layout list walk stops at a freed node (guard, logged) |
| `1CF49C` | the right-eye image is not built |
| `1C4EA0`, `289C50`, `1C4F40`, `154E78`, `154E7C`, `2F3104`, `2F30B0` | file cache: resident files kept across scenes, empty slots reused |
| `2727C4` | resident models keep their buffers in FCRAM |
| `16A170` | test option: World 1's courses swapped with another world's |
| `2DC68C` | widescreen: the world camera 16/15 wider |
| `1E44B4`, `1E4614` | earlier widescreen: camera aspect (inactive now, the factor stays 1) |
| `1E450C`, `1E4704` | the main cameras' projections noted for the renderer |
| `140408`, `140460`, `140558` | right stick camera; also the course step the cheats run on |
| `158A38` | the item box HUD noted, for the refill cheat |
| `12CC84`, `12CCB0`, `12CD38`, `12CF30`, `12CFFC`, `31088C` | the two 3D mode guides are never shown |
| `2710B8` | sound effects by name, for rumble |
| `258EA4` | moon jump |
| `2DDD10`, `290690`, `2907C8`, `290B10`, `289DD4`, `289DEC`, `1BF658`, `109264`, `109280`, `154DB0`, `1BB8FC`, `1E3150`, `290858` | probe tracing of the resource system only (`MSR_RESLOG`) |

Game structures found along the way, useful for anyone continuing:

| What | Where |
|---|---|
| Player data | `[0x3E23C4] +0x14 +0x1C +0x90 +0x1B0`, then `+0x20` game data (records at +4, current index +8, 0x60 bytes each) |
| Player record | +0x04 coins, +0x06 power-up, +0x07 stocked item, +0x28 creation date, +0x3E lives |
| Course live copy | the same object's +0x24: +0 coins, +4 power-up, +8 item, +0x18 timer |
| Main loop wait | `F_001CEE48`, interval in VBlanks at `[this+0x5C]` |
| Frame draw | `F_001CF3F0`: left image, right image, bottom screen |
| World camera | `F_002DC614` (frustum by `F_002958F8`) |
| Course camera turn | `F_00140408` (+-30 degrees, from the D-pad) |
| Item box HUD | made by `F_00158A00`, shows an item by `F_0015897C(hud, item)` |
| Sound effect by name | `F_002710B8` |
| File request array | `F_00109264` lookup; requests 0xBC bytes: +8 name, +0x50 state, +0x94 heap, +0xB8 archive |
| Course table | `GameSystemDataTable.szs` / `CourseList.byml`, read by `F_0016A114` |
| hid library | section pointers at `0x1F39B8` |
| Save | `GameData.bin`, 18,444 bytes |

---

## 12. Performance: what was found and gained

Measured on the console, roughly in the order they were made. Scenes differ between rows, so only compare within a row.

| Change | Before | After |
|---|---|---|
| Framebuffers outside VRAM get GPU slots | 1-1 at 26 pictures/s | 58 to 59 |
| Right-eye framebuffers on the GPU | 1-1's water at 27 | 59.8 |
| Right-eye draws skipped | 61k draws per 5 s | 33k |
| VBlank locked to the display | 30 to 48 late pictures in 300 | 0 to 2 |
| RomFS chunk cache | 233 ms of file reads entering 1-1 | 71 ms |
| RomFS read ahead | 0.5 to 1.1 s of reads per load | 0 to 1 ms |
| Flat dispatch table | | 3 to 10% less game time |
| Replay reuses live draw data | 34 us a replayed draw | 7.5 |
| Screen output on its own queue | 30 to 90 late per 5 s at 3x | 3 to 54 |
| Render target compression at 3x | 1,350 ms of draws per 5 s | 1,215 |
| HD pack read in the background | 34 loads, 1.24 s of hitches | none |
| Fragment values unpacked once per draw | 1.35 ms for the costliest draw | 1.01 |
| GPU flush every 32 draws or 2 ms (was 256) | 2.5x: 30 to 77 late per 5 s | 1 to 8 |
| Receipt written by its own thread | 100 to 125 ms freeze every 5 s | none |
| The game no longer builds the right eye | game threads 42% of a core | 37% |
| Descriptor sets reused, then kept for good | 18.9 us a draw | 0.7 |
| In-between pictures on their own thread | game threads 63% | 41% |
| Lighting table images kept | 19,000 uploads, 40,500 barriers per 5 s | 0, 2,400 |
| Command list fast paths | 1,190 ms per 5 s | 816 |
| Both of those, whole effect | game threads 42% | 34% |
| Narrow-camera rule limited | binoculars at 14 pictures/s | 60 |
| Matching 3.4x faster, same pairs | Special 8 map at 22 pictures/s | 60 |

Tried without gain and taken out again: uniforms through ring memory, Lean GPU sync, showing every picture a refresh
later, pushing the fragment uniform block only when changed, CPU boost while loading, moving live draws off the game's
core (the game waits for its GPU commands anyway, so measured but not built).

Clocks: at a forced 1,020 MHz the test course still held 60 with the game's threads at 53 to 55% (34 to 36% at
1,785 MHz). An overclock service on a console can override the port's clock setting.

---

## 13. The bugs worth remembering

| What was seen | Cause | Fix |
|---|---|---|
| Item box Mushroom garbled | every scene change emptied the file cache, so resident files were read twice and resident models got VRAM the next scene overwrote | `file_cache.c`: resident requests survive; resident models' buffers in FCRAM |
| World 1's castle closed the game | the port's own stall check: 250 surplus semaphore counts drained with identical calls looked like a hang | signals get a much larger allowance |
| Dates in 2054, a save starting over | tick rate `0xFFFFFFFF` in the shared page | date block filled before the game starts |
| "New Game" on saved files | the game asks whether the file's owner Mii is empty; without Mii data it always is | creation date counts too |
| Sky and most of the course missing | early exits from IF blocks in 4 of 8 vertex shaders | guards in the translator |
| The other screen's picture for a moment | the frame plan, tuned on Metroid, skipped needed draws | frame plan off |
| Crash at "Return to course selection" | our own patch had half hidden a layout, whose animation list then pointed at a freed node | all of its show paths skipped |
| Binoculars all blue | zeros as gyroscope calibration: division by zero | a 3DS's calibration values |
| Mii face garbled | immediate-mode draws not implemented, and the input permutation ignored in them | `imm_as_arrays` |
| Crash in play (jumping) | textures drawn in FCRAM were copied back much later, over memory the game had reused | read back at once; in-between pictures leave them alone |
| Striped floors in 1-3 | a signed lighting lookup of exactly 1.0 was rounded again and read the table's -1 end | `lut_at` |
| Mist missing in 1-3 | fog was not implemented at all | implemented |
| Freeze every 5 s | the statistics report was written and flushed on the game's thread | log thread |
| Shimmer while scrolling | our butterfly fix left fast-turning objects still for one refresh | keep the rotation, blend the place |
| Black screen after about 30 course starts | ended game threads never gave their scheduler slot back (32 slots) | slots freed; 42 deaths in a row tested |
| Special 8's map at 22 | matching hundreds of identical sparkle draws, 35 ms a frame | one-pass matching |
| In-between pictures made, 0 shown | three top buffers in turn, one slot | a slot per buffer |
| Homebrew menu said 0.0.1 in every build | the version was written into the build script | read from the source |

Two patterns stand out. First, **our own earlier fixes caused later bugs** (the guide patch, the butterfly rule, the
widescreen rule, the stall check, inherited tuning): when something new breaks, look at what was changed last. Second,
**the port's diagnostics can be the fault** (log flushing, burst saving, text logs in the in-between thread).

---

## 14. Testing

### Level 1: the PC probe

The same generated code and services on Linux with a reference renderer. No console, no risk, repeatable input.

```sh
MSR_SECONDS=90 MSR_INPUT="A@30-30.3,A@34-34.3,CRIGHT@55-58" \
MSR_FRAME_EVERY=60 build/probe/sm3dl_probe extract runs/name
```

`MSR_INPUT` holds buttons over game-time ranges (`A B X Y L R START SELECT UP DOWN LEFT RIGHT`, circle pad
`CUP CDOWN CLEFT CRIGHT`, right stick `RSUP ...`, `TOUCHITEM`, a touch anywhere `T<x>_<y>`). A run starts from `<run>/save`, `<run>/save_ext7` and
`<run>/save_cec` together. Section 20 lists the switches.

### Level 2: captures

ZL + ZR + minus on the console (or `MSR_CAPTURE` on the probe) saves two consecutive frames: PICA state, VRAM, every
GPU command. `MSR_REPLAY` replays them on the PC, with the in-between picture. `rpall.sh` replays the test set and
compares with `captures/baseline.txt`. While capturing on the probe, `MSR_NO_RIGHT_EYE=1` is required, or both frames of
a pair are the same.

### Level 3: the console

Scripts drive the Switch over sys-botbase and FTP: start the build through the homebrew menu, press buttons, take
screenshots, check each step against the picture, quit cleanly, fetch the receipt. `world_swap.txt` puts any world's
courses into World 1's slots so that a save with only World 1 open reaches everything.

Rules for the shared development console, every one of them learned from an accident:

1. Check that **no title is running** and look at a screenshot. An empty title id is also what applet-mode homebrew
   gives. If anything runs, touch nothing: no files, no buttons.
2. Use the test profile. Compare the console's save with the last known restore point first; if it differs, the user has
   played, and the console's save is the new restore point.
3. Put back the save, `settings.ini` and `burst.txt` after every run and compare them byte for byte.
4. Never press anything after a failed launch. Stop the script when the game dies. Never force-close while an error
   dialog is up (it crashed the system's applet manager once).
5. Keep runs short and announce them: someone may be watching the TV.
6. After copying a build, read it back and compare.

### Level 4: the user

Real play found what scripts could not: floor stripes, shimmer, the waterfall, missing item box, sound hitches. What
made those reports useful: burst pictures on a right stick click, the console's 30-second recordings, the receipt of the
same run, and, once, a tool built for that one fault (the flash catcher).

### The big sweeps

- About 95 courses (every course of both sets of worlds) entered, about 20 s each, receipts split per course: 30 game
  frames shown at 60, no warnings.
- Two automated rounds through all 16 worlds: 32 courses, 57 tab jumps, each as expected.
- 42 deaths in a row; 10 minutes of title demos at 3x.

---

## 15. Timeline and releases

| Date | What |
|---|---|
| 11-10 | Dump extracted; function finder; translation; the probe reaches the services |
| 11-11 | First pictures on the PC; first Switch build into World 1-1; full speed; sound; VBlank lock; 60 fps begun |
| 11-12 | 60 fps working; 2.5x; compression; automatic resolution; StreetPass; cheats; HD textures; **0.1.0** |
| 11-13 | Item box Mushroom, castle stall, clock; single screen; all worlds load; widescreen, FXAA, motion, rumble; **0.2.0** |
| 11-14 | World camera widened; right stick camera; Mii crash fixed; GPU flush fix (smooth 60); save backups; **0.3.0** |
| 11-15 | Widescreen HUD; Mii face and own Mii; control schemes; crash, stutter, floor stripes; fog; **0.4.0, 0.5.0** |
| 11-16 | Hunt for the scroll shimmer; new port menu look |
| 11-17 | Shimmer confirmed gone; right eye not built; castle flames; descriptor reuse |
| 11-18 | In-between thread; lighting tables; descriptor table; command list paths; **0.6.0, 0.7.0, 0.7.1** |
| 11-19 to 21 | In-between pictures: scenery, rotations, particles, waterfall, plant shadow; captures replayed on the PC |
| 11-22 | Touch-only screens given buttons; photo album; thread slot hang; full sweep; Special 8 map; **0.8.0** |
| 11-24 | Item box in every world; L/R world tabs; 16-world rounds; **0.8.1**; intro, name and author; **0.8.2** |

| Release | Commit | Focus |
|---|---|---|
| v0.1.0 | `9c85805` | World 1 playable, 60 fps, cheats |
| v0.2.0 | `07b834a` | every world, single screen, widescreen, motion, rumble |
| v0.3.0 | `3323c7c` | real widescreen camera, right stick, loading, 2.5x default |
| v0.4.0 | `3f9b8ac` | control schemes, HUD at the corners, Miis |
| v0.5.0 | `375e922` | stutter, stripes, crash, fog |
| v0.6.0 | `0487355` | in-between thread, right eye, fire |
| v0.7.0 | `aa81f19` | lighting tables, descriptors, command lists |
| v0.7.1 | `ffe7e9f` | in-between slots, automatic resolution |
| v0.8.0 | `5f76d2d` | black-screen hang, no touch screen needed, full sweep |
| v0.8.1 | `829f5bc` | item box and tabs in every world |
| v0.8.2 | `c6ef4ba` | intro, homebrew menu name, author and version |

Notes on numbers:

- Personal test builds had their own numbering up to 0.9.37, which is why the log speaks of 0.9.x before 0.8.0. From
  0.8.1 the builds and the releases share one number.
- The history was rewritten twice, to change the commits' author details. **Commit hashes quoted in the progress log
  before 0.8.0 are not on the branch any more** (the commits are there under new hashes).

### Making a release

1. Set `MSR_VERSION`; write `docs/release-X.Y.Z.md` (what is new, what was tested, what is not confirmed).
2. Build from the work folder; check the NRO's time, the output and the version in the homebrew menu.
3. Test on the console; write the progress log entry with the run numbers.
4. `git status`: nothing game-derived. Scan the whole outgoing diff for names, e-mail addresses, keys, addresses,
   logins and local paths.
5. Commit under the project's name with the no-reply address; tag; push; `gh release create` as a pre-release, **source
   only, no assets**.
6. Make the personal zip in the work folder, never in the repository, and keep only the newest.
7. Check what is really there: the tag's commit, the release's assets, the repository's visibility.

The personal zip holds `switch/sm3dl/` (NRO, the extracted game files, the Mii files, the HD pack), an
`optional_from_dev_switch/` folder with the user's own save and settings, and a README. It contains game data and is
for its owner only.

---

## 16. How we worked

The project was made by Thorhax and Claude Code together: Thorhax set the goals, played, judged and decided; Claude
Code did the reverse engineering, wrote the code, ran the tests and kept the records. Much was done overnight with
standing permission to continue and to use the console.

What made that work:

- **One log, with evidence.** `docs/progress-log.md` has an entry per session: what was seen, what was measured, what
  the cause was, what is *not* shown. Dead ends and corrections stay in it. This document could be written because of it.
- **Measure first.** Nearly every performance gain came from a new line in the receipt, not from an idea.
- **"Not confirmed" is a state.** Release notes list what nobody has checked.
- **Ask for the right evidence.** "It shimmers" cannot be measured; a burst or a recording taken while it happens
  can, with that run's receipt.
- **Clear limits.** Game data never leaves the work folder; pushes only on request; nothing private in commits or in
  requests to outside services; the user's saves are sacred.
- **Read others, copy nothing unlicensed.** GPL projects were read for ideas only.

---

## 17. Mistakes and lessons

| What happened | Rule since |
|---|---|
| A build failed quietly and the old NRO was sent and "tested" | check the NRO's time and grep the output after every build |
| A fix was reported as working before it was verified; "not much has changed" | verify with the outcome counter and a burst before saying fixed |
| A theory was called the cause (several times) | say "theory" until it is shown; correct the record when wrong (0.7.0's notes were) |
| A receipt number was misread for a day (GPU time of draws) | know exactly where a meter starts and stops |
| Only the code's version was checked, the homebrew menu said 0.0.1 for the whole project | check what the user sees, not only the source |
| Test scripts pressed buttons on the HOME menu after a failed start, once into the user page | check the screen before every press; stop at the first failure |
| A refused start let the end step write an old save over the user's newer one (put back at once) | no end step without a started game; a fresh copy before every run |
| A stale copy of the settings was restored over the user's changes | refresh the restore point before each session |
| A force-close during an error dialog crashed the applet manager | never close after a failed launch; errors as plain text |
| A clean-up deleted folders by name: captures, shader records and seeds were lost | list the contents and search scripts and docs for the path first |
| Scratch files were kept in temporary storage only, and it filled up once | anything worth keeping goes into the work folder |
| Experimental builds were seen by the user on the TV | announce runs; keep them short |
| A screen test knew only World 1's colours | test recognisers against all kept pictures of all worlds |
| Looser matching rules, tuned on eleven captures, broke scenes those did not show | live runs over whole scenes as well as the captures |
| Lighting table uploads (19,000 per 5 s) were found only in week two | count operations (uploads, barriers) early, not only milliseconds |
| The build was run from the wrong folder | from the work folder only |

`docs/pitfalls.md` has MSR-nx's own list (ARM, uam, deko3d).

---

## 18. State, limits and open ideas

**Not confirmed**: HOME or sleep during the intro; the first jingle after it by ear; anything StreetPass.

**Limits by design**: the game's logic runs at 30; in-between pictures add about 17 ms of delay; USA version only; a
512 MiB window is needed, so the homebrew menu must be opened over a suitable full game; no NRO is distributed.

**Touch**: StreetPass screens were never reached; the pointer is there for them.

**Test kit gaps**: World 1-3's waterfall has no replay capture any more; 11 of the pack's 465 fragment configurations have
no record (fine while `pica_fsh.glsl` stays as it is). The 199 configurations recorded on 11-24 are not in the
pack; a trial pack of 1,314 shaders was made and not shipped.

**Ideas not done**: true 60 (changing every step of the game), gas fog, per-course replay of the whole game to its end,
other regions, rumble on a single stomp (enemies' sounds are played another way).

---

## 19. Using this process for another 3DS game

1. **Check the basics.** Decrypted dump, title id, region; CRO modules (none here: a game with modules needs more);
   services in the exheader; 30 or 60 fps.
2. **Extract and hash.** Adapt `extract_3ds.py`; pin the SHA-256 values.
3. **Find the functions.** `find_functions.py` is not tied to this game except for the constructor table. Expect new
   instruction shapes: run `test_insns.py` until the only differences left are understood.
4. **Run the probe early.** It stops at the first missing service or function and says which. Most of the bring-up is
   a loop of: run, read the receipt, add what is missing. Zeros as a service's answer are dangerous (a zero gyroscope
   calibration blanked the binoculars); answer like a real console.
5. **Pictures on the PC first**, with the reference renderer. Only then the Switch.
6. **Put meters in from the first Switch build**: pictures, refreshes, late ones, time per job, uploads and barriers.
7. **Turn off inherited tuning** (frame plan, matching limits) until it is shown to hold for this game.
8. **Pacing, then sound, then speed, then features.**
9. **Find the main loop's wait.** If the game steps per frame, use the in-between pictures; start with the rules in
   section 8 and expect new ones for its particles and scrolling textures.
10. **Reach everything.** A level-swap hook and a finished save are worth more than any amount of scripted play.
11. **Look for resources that run out** in long sessions: thread slots, handles, heaps.
12. **Find the touch-only functions** in the layout files and text, and give each a button.

What carries over unchanged: generator, scheduler, most services, DSP, renderer, shader tools, in-between machinery,
probe, rig, port menu, intro. What is game-specific: section 11, `file_cache.c`, `bottom_kind()`, the widescreen camera
hook, cheats, rumble names, the HUD rules.

---

## 20. Reference: files, settings, test switches

### Source map

| Path | Contents |
|---|---|
| `tools/extract_3ds.py` | dump to files, hashes checked |
| `tools/analyze/` | function finder, cross-references |
| `tools/gen/` | decoder, translator, patches, instruction tests |
| `tools/shaders/` | vertex translator, fragment configurations, pack |
| `tools/switch/` | Switch build, uam build |
| `tools/capture/`, `tools/tests/` | replay comparison; VRAM kernel, vertex generator and audio stretch tests |
| `tools/texpack.py`, `mii_romfs.py`, `mii_qr.py` | HD textures, Mii archive, own Mii |
| `runtime/cpu/` | CPU state, memory access, dispatch |
| `runtime/os/` | memory, scheduler, kernel calls, services, sound, file cache, log |
| `runtime/gpu/` | command lists, reference renderer, in-between pictures, captures |
| `runtime/gpu/dk/` | the deko3d renderer and its shaders |
| `runtime/switch/` | main program, port menu, output shaders, intro |
| `runtime/probe/` | the PC program |
| `rig/` | console test scripts (`rig.env` with addresses and logins is never committed) |
| `docs/` | this document, log, release notes, pitfalls, MSR-nx's design and log |

### `settings.ini`

`layout`, `clock`, `gpu`, `fps` (counter), `sync`, `copies`, `scale` (**an index**: 0 1x, 1 1.5x, 2 2x, 3 3x, 4 2.5x),
`fps60`, `drs` (automatic resolution), `hd`, `motion`, `motion_sens`, `wide`, `aa`, `rumble`, `cam`, `cam_inv`, `hud`,
`scheme` (0 3DS, 1 Switch), `smooth_tex`, `cheat_lives`, `cheat_coins`, `cheat_jump`, `cheat_item`, `bind0`...

### Test files in the game folder (console)

Never left on a user's card.

| File | Effect |
|---|---|
| `intro_off.txt` | no intro |
| `burst.txt` `T N [sum] [off]` | N output pictures (at most 24) from T s, or at each right stick click if T < 0. Sum: 1 draws kept, 2 unusual texture restarts, 4 flash catcher. Off: `MSR_INTERP_OFF`'s sum |
| `world_swap.txt` `N` or `N a b` | World 1's courses from world N (9 final castle's, 10 to 17 special worlds) |
| `cpu_mhz.txt` | CPU clock forced and held |
| `gpu_profile.txt` | the second to start timing 20,000 draws one by one |
| `gpu_aniso.txt` | HD textures' anisotropy |
| `dbg.txt` | renderer switches (draw classes, mips, lights, fog), see `dk_draw_inner` |
| `drs_test` | automatic resolution thresholds (down, late, up) |
| `record_sound.txt` | seconds of sound into `sound.wav` |
| `quit_dump.txt` | game memory words in the receipt at quit |
| `rumble_test` | a rumble every 5 s |
| `right_eye.txt`, `interp_sync.txt`, `present_shared.txt`, `threads_default.txt`, `vsync_lock_off.txt`, `no_compress` | the older way, for comparisons |

### Probe switches (environment)

| Group | Variables |
|---|---|
| Run | `MSR_SECONDS`, `MSR_INPUT`, `MSR_FRAME_EVERY`, `MSR_FRAMES_AFTER`, `MSR_WAV`, `MSR_WORLD_SWAP`, `MSR_TEXPACK`, `MSR_NO_RIGHT_EYE` |
| Captures | `MSR_CAPTURE`, `MSR_CAPTURE_AT`, `MSR_REPLAY`, `MSR_DUMPRT` |
| In-between | `MSR_INTERP`, `MSR_INTERP_DRAWS`, `_OFF`, `_SKIP`, `_OUT`, `_LOG`, `_CUT`, `_AFTER`, `_BENCH` |
| Draws | `MSR_DRAWLOG`, `MSR_DRAWVS`, `MSR_PIXWATCH`, `MSR_TGTLOG`, `MSR_TRACEDRAW`, `MSR_STLOG`, `MSR_WORLDLOG`, `MSR_FULLLOG` |
| Textures, shaders | `MSR_TEXLOG`, `MSR_TEXDUMP`, `MSR_TEX2DUMP`, `MSR_FS_DUMP`, `MSR_VS_DUMP` |
| Memory | `MSR_MEMDUMP`, `MSR_POKE`; in the watch build (`MSR_RDWATCH`) `MSR_RDW`, `MSR_WRW`, `MSR_WRVAL`, `MSR_WRNEW` |
| Who did it | `MSR_CL_STACK`, `MSR_CAM_STACK`, `MSR_DMA_STACK`, `MSR_FSWRITE_STACK`, `MSR_TRACE_CALLFROM`, `MSR_RESLOG`, `MSR_WAITHIST`, `MSR_SELOG`, `MSR_SWAPLOG`, `MSR_CLDUMP` |

`MSR_INTERP_OFF` sum: 1 rotations, 2 slides, 4 all looser pairings, 8 slot shifts, 16 far particles, 32 sprites without
depth, 64 to 1024 each pairing pass.

### Crash reports

Atmosphere's report gives `sm3dl + 0x...`. Resolve it against the ELF of **that** build (`build/nx/nxout/sm3dl.elf`) with
`aarch64-none-elf-nm -n` or `addr2line` in the devkitA64 container; names like `F_0024B930` are game functions. Keep the
ELF of every build that goes to a console.

### Button combinations for testing

| Buttons | Does |
|---|---|
| L + R + plus + minus | quit |
| both sticks in | picture to the Album |
| ZL + ZR + minus | two-frame capture |
| right stick in, with `burst.txt` | a burst |

---

## 21. Credits and glossary

**Base:** MSR-nx by FurryLilManChild (MIT). **Built with:** libnx (ISC), deko3d (zlib), uam (zlib, Mesa parts MIT),
pl_mpeg (MIT), FreeType with HarfBuzz, libpng, bzip2 and zlib, devkitPro's
devkitA64. **Read for understanding, no code copied:** zakuro (MIT), msr2ds (GPL-2+),
TriAevum-Switch (GPL-3), dekopon (GPL-2), super-mario-3d-land-recompiled (MIT), 3dbrew. **Cheat codes' item numbers and
moon jump:** jvhellraiser's CTRPF list. **HD pack used for testing:** HenrikoMagnifico. Licenses are in `NOTICE.md`.

Super Mario 3D Land is Nintendo's. This project is not affiliated with Nintendo and contains no game data; every user
supplies their own dump.

| Term | Meaning |
|---|---|
| Guest / host | the 3DS side / the Switch or PC side |
| Baton | the lock that lets one game thread run at a time |
| FCRAM / VRAM | the 3DS's main memory / its 6 MiB of video memory |
| PICA200 | the 3DS's GPU |
| GX command | a 3DS GPU queue entry: command list, fill, transfer, copy, DMA |
| Display transfer | the copy from render target to framebuffer |
| Latch | the moment a framebuffer is taken for display |
| Draw's signature | what identifies "the same draw" in two frames |
| A, B | the older and newer of two game frames |
| In-between picture | the picture halfway between A and B |
| Probe | the port on a PC with a reference renderer |
| Receipt | a run's log |
| Burst | consecutive output pictures, saved losslessly |
| Resident heap | memory the game keeps across scenes |
| uam | the deko3d shader compiler |
| NACP | the NRO's name, author and version block |
