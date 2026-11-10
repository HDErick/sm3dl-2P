# SM3DL-nx progress log (newest first)

MSR-nx's own log is kept as docs/msr-progress-log.md for reference.

## 2026-11-11 (night, 2): on the Switch, into World 1-1

- First Switch build: libuam built for the Switch (tools/switch/uam/build.sh skips a ccache
  launcher in meson's compile commands); sm3dl.nro 17 MB. rig/run_test.sh and rig/play_test.sh
  launch it through hbmenu (nxlink), drive it over sys-botbase and fetch the run's receipt.
- On the console: logo, first-run dialogs, file select, the storybook opening, the World 1 map
  and World 1-1 with Mario, rendered by deko3d; about 60 pictures per second at boot, 45 to 55 in
  1-1 with the GPU mostly idle.
- Rendering: 4 of the game's 8 vertex shader configurations have an early exit (JMPU at 107 to
  12E out of an IF block inside a subroutine); they ran on the GPU interpreter and drew wrongly
  (most of the sky and the title course missing). pica2glsl.py and vsgen.c now turn a forward jump
  out of an IF/JMP block into a flag that guards the rest of each enclosing block up to the
  target. Probe check: 745,710 draws, 4,474,260 vertices, 0 differ; vsgen_test: identical.
- Entering 1-1 ran the 3.3 MB resident heap (created at 0x101D5C) out of memory: the boot-time
  resident archives (ObjectData/SuperStar.szs, CoinCollect.szs, LayoutData/HeadPause.szs, ...)
  are loaded a second time into it when a scene asks for them (gdb on the loader F_002DDD10 and
  the heap allocator F_002F3194). Stopgap: PATCHES 0x101D48 makes the heap 8 MB. The lookup that
  should find the resident copies is still to be found.
- Probe: Break dumps the memory the registers point at; gdb recipes for allocation and load logs
  (tools in the scratch notes, not committed).
- Known: L + R + plus + minus quits with an error (a thread still running after unload); the Mii
  database is not created in shared extdata on the Switch.

## 2026-11-11 (night): first pictures on the PC probe

- Function finder: decode cache and targeted re-walks (6.5 min to 36 s); fixed two endless
  loops (dropped entries came back from the data rescan; a refused gap entry counted as added).
  Other-mode conflicts now drop the pointer-found Thumb side (the game is 99% ARM); the symmetric
  rule had dropped real ARM functions 0x2B061C and 0x178860. Pointed-to starts with a prologue
  are kept even inside another function. 17,173 functions.
- fs: archives 6 and 7 (extdata, shared extdata) are host folders next to the save folder; the
  game creates /ubll.lst and /CFL_DB.dat (Mii database) in shared extdata on first run.
- fs: archive 0x2345678A (another title's content) reads <extract>/sys_<title id>.romfs. The game
  loads CFL_Res.dat from the system Mii Data archive 0004009B00010202; without it the Mii setup
  parsed an unfilled buffer and crashed (watchpoint: F_0011379C converts a 20-entry table in
  place, source and destination overlapping). generate.py PRE_PATCHES: F_0010D298 returns 2 (its
  own "cannot") when sys_0004009B00010202.romfs is missing; the caller carries on without Miis.
- APT: GetAppletInfo and GetProgramId returned Metroid's title id. Library applets: a Request
  parameter is answered with a Response from the applet, StartLibraryApplet with WakeupByExit
  (applet closed). The game asks applet 0x406 after the StreetPass question.
- Probe pictures (reference renderer): the SUPER MARIO 3D LAND logo on the top screen and the
  first-run dialogs on the bottom screen (Welcome, StreetPass), advanced with A.
- Tools: tools/analyze/xref.py (literal, adr and pc-relative references to an address).

## 2026-11-10: fork, extraction, function discovery, translation, PC probe

- Dump: decrypted USA cartridge, title 0004000000054000, CTR-P-AREE. ExeFS code compressed.
  code.bin sha256 c705711154b1c514d7a0b5d133fabff42834110b198bd4cf86397d0d1c1597e9 (3,096,576 bytes),
  exheader.bin 01f86be6de4921dfda7aa74c390ab3243ba981482140bc8efb0c62fc51697b70,
  romfs.bin 5ff40bcfa56d5c0fe6cbfcfaf177aff983959ff987fb770843216fe2b7bb4159 (300,437,504 bytes).
- Layout: text 0x00100000 (2,758,524 bytes), rodata 0x003A2000 (257,616), data 0x003E1000
  (76,244), bss 251,524, stack 0x20000. No CRO modules. Services in the exheader include
  APT:U, fs:USER, gsp::Gpu, hid:USER, dsp::DSP, cfg:u, ptm:u, mic:u, ndm:u, boss, cecd, frd, ac.
- tools/extract_3ds.py: SM3DL hashes, also writes layout.json.
- tools/analyze/find_functions.py (new, MSR-nx used msr2ds's list): recursive descent from the
  entry, the constructor table (616 self-relative entries at 0x3A0DDC, called by a loop at
  0x3A0D9C), literal-pool and data pointers into text, pc-relative addresses (adr and
  `ldr rX, =k; add rX, pc, rX`), and prologues in uncovered gaps. Data-found entries inside
  code of the other mode are dropped; direct calls set a function's mode over pointer bit 0;
  Thumb candidates with Thumb-2-only instructions are rejected (the ARM11 is ARMv6K).
- Translator additions: ARMv6 SIMD and saturation (usat/ssat/usat16/ssat16, smlaXY/smulXY,
  smlad/smuad/smusd and X forms, qadd16/qsub16/qasx/qsax, sadd16/ssub16/sasx/ssax, uhadd8,
  uxtb16/uxtab16/sxtab/uxtab/uxtah, pkhtb, rev16, revsh). Q and GE flags not modelled: the game
  has no mrs, msr or sel. Old-style register calls (`mov lr, pc` or `add lr, pc, #k`, then
  `mov pc, rX`) are calls. Float library helper 0x3A0B68 returns to one of 4 slots after its call.
- Inherited bug fixed: thread calls on 0xFFFF8000 (current thread) failed; only 0xFFFF8001 was
  accepted (svc GetThreadPriority returned an error and the game called Break).
- Instruction tests against Unicorn: remaining differences are only the unmodelled Q/GE flags,
  addresses that wrap past 0xFFFFFFFF or sit at 0 (test artifacts), and Thumb-2 forms that are
  data.
- PC probe on Linux (tools/build_probe.sh, tools/pipeline.sh): whole game compiles in under
  3 minutes on 7 jobs. Runs reached: srv, 5 threads, APT wakeup, ndm, cfg, fs (RomFS opened,
  hundreds of reads), gsp (interrupt queue registered), mic, dsp.
