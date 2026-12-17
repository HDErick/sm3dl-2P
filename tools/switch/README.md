# Switch build

Use the native devkitPro tools or the devkitA64 Docker image. Run from a working directory with the generated `gen/` folder and `extract/romfs.bin`.

- On Windows, run `python tools/switch/nxbuild.py --repo <checkout> --gen <work>/gen --out <work>/build/nx --romfs <work>/extract/romfs.bin --dkp C:/devkitPro --libuam <libuam.a>` from the checkout.
- With Docker, run `<checkout>/tools/switch/build_nro.sh` from the working directory. Set `MSR_ROMFS` to use an extracted `romfs.bin` at a different path.
- If you run `nxbuild.sh` directly inside a container, mount the checkout's tools at `/s/tools` or set `MSR_ART_TOOLS` to that mount.

Pass `--pack <shaders.pack>` to embed a precompiled shader pack in the NRO. The Docker wrapper picks up `build/nx/shaders.pack` automatically. The runtime compiles shader configurations missing from the pack as they are encountered.

The output is `build/nx/nxout/sm3dl.nro`. Install it alongside the extracted game files in `sdmc:/switch/sm3dl/`. The player picker appears after save selection and uses the file-select artwork and fonts from the provided dump. Choose with the D-pad or left stick, confirm with A, or go back with B.

Choose **2 Players** to open the Switch controller setup. Assign both controllers in the order you want to play, then confirm. Controller 1 controls player 1, and controller 2 controls player 2. Each player has their own movement, action, and revive inputs. Canceling controller setup returns to the player picker.

The NRO and generated files include game data for your own console. Keep them out of source control.
