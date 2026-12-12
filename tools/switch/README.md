# Switch build

Use the native devkitPro tools or the devkitA64 Docker image. Run from a working directory with the generated `gen/` folder and `extract/romfs.bin`.

- On Windows, run `python tools/switch/nxbuild.py --repo <checkout> --gen <work>/gen --out <work>/build/nx --romfs <work>/extract/romfs.bin --dkp C:/devkitPro --libuam <libuam.a>` from the checkout.
- With Docker, run `<checkout>/tools/switch/build_nro.sh` from the working directory. Set `MSR_ROMFS` to use an extracted `romfs.bin` at a different path.
- If you run `nxbuild.sh` directly inside a container, mount the checkout's tools at `/s/tools` or set `MSR_ART_TOOLS` to that mount.

The output is `build/nx/nxout/sm3dl.nro`. Install it alongside the extracted game files in `sdmc:/switch/sm3dl/`. The player picker appears after save selection and uses the file-select artwork and fonts from the provided dump. Choose with the D-pad or left stick, confirm with A, or go back with B. In co-op, controller 2 moves the second brother. The action buttons are shared during gameplay.

The NRO and generated files include game data for your own console. Keep them out of source control.
