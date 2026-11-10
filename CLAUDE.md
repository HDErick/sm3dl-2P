# SM3DL-nx

Native Nintendo Switch homebrew port of Super Mario 3D Land (3DS, USA, title 0004000000054000,
CTR-P-AREE) by static recompilation. Forked from MSR-nx (FurryLilManChild/MSR-nx, MIT), the
Metroid: Samus Returns port; most `runtime/` and `tools/` code comes from there.

## Layout

- `../assets/`: the dump (never committed).
- `../extract/`: code.bin, exheader.bin, layout.json, romfs.bin (from `tools/extract_3ds.py`).
- `../analysis/`: function discovery output (`tools/analyze/find_functions.py`).
- `../gen/`: generated C (`tools/gen/generate.py`).
- `../.venv/`: Python with capstone 5.0.3 and unicorn 2.1 for the tools.
- `docs/progress-log.md`: newest first, one entry per session, with evidence.

## Rules

- Never commit game data or anything derived from it: dump, code.bin, exheader, RomFS, generated
  code, analysis output, shader packs, NROs. Run `git status` before every commit.
- Game functions are real C functions with real calls and returns, game memory is plain memory,
  3DS services are native code, hardware only through a thin layer.
- Renderer on the Switch: deko3d (inherited from MSR-nx).
- Calls to an address missing from the function list are fatal at run time: keep discovery
  complete and log what is missed.

## Build and test

- Switch builds: devkitPro `devkitpro/devkita64` Docker image on this PC (see tools/switch/README.md).
- Console on the LAN: sys-botbase, FTP and nxlink; login and scripts in the MK9 project's rig
  (`/root/tmp/claudecode/xbox/mortalkombat9/mk9-nx/rig/rig.env`, never copied into this repo).
