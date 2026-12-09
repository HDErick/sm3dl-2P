# SM3DL-nx

A native Nintendo Switch port of **Super Mario 3D Land** (Nintendo 3DS, 2011), made by static
recompilation. Forked from [MSR-nx](https://github.com/FurryLilManChild/MSR-nx) (the Metroid: Samus
Returns port, MIT), which provides most of the runtime and the deko3d renderer.

It is not an emulator: the game's ARM code (`code.bin`) is translated to C and compiled for the
Switch, its 3DS system services are rewritten natively, and the 3DS graphics chip (PICA200) is drawn
with deko3d. You need your own copy of the game.

## Status (work in progress)

| Part | State |
| --- | --- |
| Code translation | 17,173 functions found and translated (own function finder) |
| Boot and menus | First-run dialogs, file select, opening story, World 1 map |
| Gameplay | Worlds 1-1 and 1-2 play at full speed (the game's own 30 pictures a second, locked to the display) |
| 60 fps | Port menu, Frame rate 60: an in-between picture drawn for every frame (below) |
| Renderer | deko3d; fog (the PICA's distance fog: its table, colour and depth direction); the game's vertex shaders all translated, fragment shaders compiled on the console and cached; resolution 1x to 3x (2.5x by default; 3x holds 60 fps in World 1 too) with automatic lowering when the GPU is busy |
| HD textures | Citra/Azahar texture packs, converted with `tools/texpack.py` (below) |
| File select | A saved file is labelled with its world (it showed "New Game" without the system's Mii data) |
| Item box | Fixed: the Mushroom was drawn broken after the World map (runtime/os/file_cache.c) |
| Clock | The console's local time (file dates, the game's own clock) |
| Stability | 10 minutes of the title demos on the console at 3x and 60 fps: steady, no errors |
| Sound | Native DSP voices and mixer (inherited); recorded on the console and confirmed by ear |
| StreetPass | Activate works once and the game stops asking; nothing is exchanged |
| Single screen | Layout "Single screen": the course name, star medals, lives and item box drawn on the top screen (port menu: Corner HUD on or off); file select, dialogs and the pause menu shown by themselves, fading in over the dimmed top-screen picture; a pointer for anything else touch-only (below) |
| 3D | The 3D mode buttons (shown at course starts and when the D-pad changes the 3D mode; touched on a 3DS) are left out |
| Widescreen | Single-screen layout: 16:9 (port menu, on by default). The game's world camera itself is made 16/15 wider, so the extra width is really drawn and nothing at the new edges is culled (the title screen's birds); the 2D interface and the other cameras' pictures are fitted in unstretched, except 2D pictures that reach both side edges (fades, wipes, backdrops), which fill the width, and the game's corner HUD (timer, coin counter, the World map's labels and item box), which keeps its distance from the wider picture's side edges (placed smoothly by how far to the side a piece is, so pieces sliding in do not jump). The World map's cameras are widened too. In-between pictures (60 fps) place every draw as its frame did |
| Smooth edges | FXAA on the top screen's picture (port menu, on by default); textures get mip levels (made on the GPU) where the game samples with them, against shimmer on distant floors |
| Sharp menus | In single-screen mode the bottom screen (file select, pause menu, dialogs) is shown from the 3D screen's large picture |
| Motion controls | The controller's motion sensor (console in handheld, Pro Controller, right Joy-Con) as the 3DS gyroscope and accelerometer (port menu: off, on, inverted; sensitivity Low by default, Medium, High = the 3DS's own scale; small turns under 2 degrees a second are ignored). The gyroscope's calibration values are a 3DS's (all zeros made the binoculars' view blank; fixed, binoculars tried on the console) |
| Rumble | From the game's sounds, while you are playing (port menu): damage, a life lost, ground pounds, breaking blocks and boards, explosions, stomping several enemies in a row, kicked shells. A single stomp does not rumble (enemies' sounds are played another way) |
| Camera | The right stick turns the course camera: left and right like the D-pad does, as far as the stick is tilted; up and down move it around Mario (up to 40 degrees; stick up lowers the camera to look up, down raises it). Let go and it eases back to the game's own view (port menu, Controls: on or off, direction reversible) |
| Intro | The Thorhax intro video plays at startup while the port loads (`runtime/switch/thorhax_intro/`); after 3 seconds any button skips it, minus and plus together at any time |
| HOME menu | The game is suspended while away and continues as before |
| Miis | With the system Mii Data archive supplied (Install, step 4) the game sets up Miis and the file select shows each file's Mii head (a file made without Mii data gets one of the game's premade Miis). The Mii library draws a Mii's face textures in the GPU's immediate mode, which the Switch renderer now draws too. Without the archive Miis are off and the "no Mii characters" notice is skipped |

Known issues:

- Every course of Worlds 1 to 8, the final castle and Special Worlds 1 to 8 has been entered and
  tried on the console, and the boss fights have been played; not every course has been played to
  its end.
- StreetPass is untried (nothing is ever exchanged with other consoles).
- Motion controls follow the 3DS's axes as documented and work in the binoculars; if tilting feels
  reversed, use "On, inverted".

## 60 pictures a second

SM3DL moves its world a fixed step per frame at 30 frames a second, so running it faster would run
the game faster. With Frame rate 60 the game keeps its 30 and the port draws one more picture
between each two of its frames: the frame's top-screen GPU commands run a second time with every
object's and the camera's transforms halfway between the two frames. These are real rendered
pictures of the scene (not blended images); the 2D interface stays as in the newer frame, and at a
scene change no in-between picture is made. It adds about one refresh (17 ms) before a picture
appears. GPU use about doubles: 2x resolution holds 60 everywhere tried; at 3x busy scenes are near
the GPU's limit; the port menu's "Lower it when the GPU is busy" (on by default) steps the
resolution down there and back up when there is room.

## HD textures

The installer includes HenrikoMagnifico's **Super Mario 3D Land 4K** texture pack (version 1.2.0b, the 1080p
version), already converted for the Switch: choose "HenrikoMagnifico's HD texture pack" (the default). It is used
with the author's permission; thank you, HenrikoMagnifico. Their page, with this and their other packs:
<https://www.henrikomagnifico.com/super-mario-3d-land-hd>. The converted pack is the release's
`sm3dl_textures.pak` (about 75 MB; `make_sd.py --hd-textures` downloads it too).

Other custom texture packs made for Citra/Azahar (files `tex1_{w}x{h}_{hash}_{format}_mip0.png` under
`load/textures/0004000000054000/`) work once converted on a PC (Python 3 with Pillow and numpy). The installer
converts one for you ("A Citra/Azahar texture pack I downloaded": the pack as downloaded, .zip, .7z or .rar), and so
does `make_sd.py --textures <the pack's archive or folder>`; by hand:

```
python3 tools/texpack.py "<pack>/load/textures/0004000000054000" sm3dl_textures.pak --max 1024
```

Copy `sm3dl_textures.pak` to `sdmc:/switch/sm3dl/`. The port menu's "HD textures" row turns it on
and off. The converter flips the images to the port's row order, keeps at most `--max` pixels a
side, adds mipmaps and compresses them (BC1/BC3); a 1080p pack (about 300 images) becomes about
72 MB. Textures are matched by Citra's original hash (CityHash64 of the texture's bytes); a pack
made only with the newer hash would not match.

## Cheats

In the port menu, all off by default and kept in settings.ini:

- **Infinite lives:** lives are kept at 99 or more.
- **Infinite coins:** coins are kept at 99, so every coin you pick up gives a 1-up.
- **Moon jump:** hold B to rise, as long as you hold it. Gentle climbs steadily and stays in view;
  Strong (the Action Replay code's speed) shoots Mario out of sight in a second.
- **Item box:** Mushroom, Fire Flower, Super Leaf, Statue Leaf, Boomerang Flower or P-Wing. Every
  level starts with it in the item box, and about a second after you use it the box is filled again.

Item numbers and the moon jump follow the community Action Replay codes for the USA game
(jvhellraiser/CTRPF-AR-CHEAT-CODES); the addresses are this port's own (the code is the same, the
memory layout is not).

## Install

### With the installer (easiest)

Download the installer for your computer from the [release page](https://github.com/Thorhax/sm3dl-nx/releases)
(Windows: `SM3DL-nx-Installer-win-x64.zip`; macOS: `osx-arm64` for Apple Silicon, `osx-x64` for Intel; Linux:
`linux-x64` or `linux-arm64`), unpack it and start it. On macOS the first start needs right-click, Open.

Choose your own decrypted dump (step 1 below), keep or change the HD textures choice (HenrikoMagnifico's pack is
included, see HD textures), and press Install. Nothing needs installing first: the installer downloads its own Python (python-build-standalone, its
packages by hash), the Switch tools it needs from devkitPro (fixed versions, checked), and this release's source and
its files (`libuam.a`, `shader-template.sealed`, and the HD textures if chosen: no game data). It then checks the
dump, translates the game's code, builds `sm3dl.nro` with the shaders, and copies everything to the SD card, reading each
file back. The first install takes 10 to 30 minutes and about 3 GB in the work folder (`SM3DL-nx-Build` in your user
folder); later ones reuse it. Then go on with step 5.

Without internet for those downloads, put the release's `libuam.a`, `shader-template.sealed`,
`sm3dl_textures.pak` and its "Source code (zip)" (`sm3dl-nx-<version>.zip`) next to the installer: it uses them instead (the Python and devkitPro downloads
are still needed once).

Everything happens on your computer, and what it makes contains the game: it is for your own console only. The
installer follows the design of SwitchWakerHD's installers ([centollOS/SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD)).

### In one command

The installer's work, from a terminal: Python 3 with `capstone` (`python3 -m pip install capstone==5.0.3`; `numpy` and
`pillow` too for HD textures) and your own decrypted dump.

```
python3 tools/make_sd.py --dump "Super Mario 3D Land (USA).3ds"
                         [--hd-textures | --textures <HD pack: .zip, .7z, .rar or folder>] [--mii <CFL_Res.dat or .romfs>]
                         [--toolchain pinned|docker|devkitpro]
```

It checks the dump, translates the game's code to C, downloads the pinned devkitPro packages (`--toolchain pinned`,
the default; or Docker's `devkitpro/devkita64` image, or your own devkitPro) and this release's `libuam.a` and
`shader-template.sealed` (checked against `tools/release_files.json`; or give them with `--libuam` and `--shaders`),
builds `sm3dl.nro` and lays out `sm3dl-build/sd/switch/sm3dl/`: copy the contents of `sm3dl-build/sd/` to the root
of the SD card and go on with step 5. A second run only redoes what changed.

### By hand

1. Dump the USA cartridge **decrypted** as a `.3ds` file (GodMode9: "Dump cartridge", "Decrypt").
2. `python3 tools/extract_3ds.py "Super Mario 3D Land (USA).3ds" sm3dl_files` writes `code.bin`,
   `exheader.bin`, `icon.bin`, `layout.json` and `romfs.bin` and checks them against the supported version.
3. Copy `code.bin`, `exheader.bin`, `icon.bin` and `romfs.bin` with `sm3dl.nro` to `sdmc:/switch/sm3dl/`
   (`icon.bin` is what StreetPass needs; without it the game says "Unable to use StreetPass").
4. Optional, for Miis: dump the system title 0004009B00010202 (Mii Data) from your own 3DS and put
   its RomFS in the same folder as `sys_0004009B00010202.romfs`. If you only have that title's
   `CFL_Res.dat`, `python3 tools/mii_romfs.py CFL_Res.dat sys_0004009B00010202.romfs` makes the file.
   Optional, your own Mii on your saved files: `python3 tools/mii_qr.py <key> <photo or bytes of your Mii's QR code> mii.cfsd`
   (the key is the 3DS's Mii QR key, from your own console) and copy `mii.cfsd` to the same folder. A saved
   file without an owner Mii (made before the Mii data was there) takes it; otherwise such a file shows
   one of the game's premade Miis.
5. Hold **R** while opening any game to get the homebrew menu with full memory, and start SM3DL-nx.
   SM3DL-nx needs a 512 MiB memory window inside that game's address space; if it says it could not
   reserve it, open the homebrew menu through a different (full, 64-bit) game.

Photos the album saves to its SD card go to `sdmc:/switch/sm3dl/3ds_sd/DCIM/` (a JPEG and a 3D MPO each). Saves are kept in `sdmc:/switch/sm3dl/save/` (a copy goes to `save_backups/` at every start, the last five kept; the port menu's "Restore save backup" puts one back and closes SM3DL-nx), Mii files in `save_ext7/`, the StreetPass box in
`save_cec/` (made when you choose Activate; nothing is ever exchanged with other consoles, it only
keeps the game from asking again at every start).

## Controls

Two control schemes (port menu, Controls):

- **Nintendo Switch** (the default): the left stick or the D-pad moves, the right stick is the camera,
  A or B jumps, X or Y dashes (hold near an item to carry it, let go to throw), L, R, ZL or ZR
  crouches (a ground pound in the air), plus pauses, a tap of minus uses the stored item.
- **3DS original**: the 3DS buttons on the same Switch buttons (A, B, X, Y, L, R; plus is Start, minus
  is Select; the D-pad is the 3DS's, its camera), ZR the stored item; every button can be remapped.

The left stick is the Circle Pad. The touch screen works in handheld mode where the bottom screen is
shown.

| Switch | Does |
| --- | --- |
| Hold minus (half a second) | Port menu, a see-through window over the dimmed game in the Switch's system font. Its pages: Display (layout (Single screen by default), widescreen, corner HUD, resolution 1x to 3x (2.5x by default), smooth edges and textures, HD textures, frame rate 30 or 60), Performance (clocks, GPU sync), Controls (scheme, right stick camera, motion, rumble, button mapping), Cheats; and on the first page Restore save backup and Show FPS |
| Right stick | Turns the camera; up lowers it, down raises it (when the pointer is not showing) |
| Left stick click | World map: Mario/Luigi (the bottom screen's button). File select: opens the screen of the file the cursor is on. Toad House photo album: Save to SD Card. (Touch-only buttons of the game; not with the right stick, that is the screenshot). The photo album is in World 3's photo Toad House |
| L / R on the World map | The world tab left / right of the open one (the bottom screen's world tabs: jump between the worlds of the row shown; the start pipes lead between the World and Special rows) |
| X / Y | A file's screen (file select): Copy / Erase; the game asks before it does either |
| ZR (3DS scheme), minus tap (Switch scheme) | Uses the item in the item box (a tap on it; works docked and with the bottom screen hidden; remappable) |
| Right stick held in (half a second) | Single screen: shows or hides a pointer over the bottom screen (the World map's world tabs, any touch button); the right stick moves it, ZL touches; it goes away 5 s after the last use |
| ZL | Single screen: touches where the pointer is |
| Minus (tap) | Single screen: pauses (the game's Start); otherwise Select |
| Right stick click | Other layouts with the stick camera off: the next screen layout (when no 3DS button is mapped to it) |
| Both sticks pressed in | Picture of the screen into the Switch's Album (without the frame counter or the port menu) |
| L + R + plus + minus | Quit (back to the homebrew menu) |

## Building

The game's code is generated from your own `code.bin`, so there is nothing to build without the
game. From the folder that holds `extract/` (and a Python venv with capstone and unicorn):

1. `tools/analyze/find_functions.py extract analysis` finds the functions.
2. `tools/gen/generate.py extract analysis/functions.csv gen` translates them to C.
3. `tools/build_probe.sh` builds the PC probe (Linux); `tools/pipeline.sh` runs 1 to 3 and a probe run.
4. `tools/switch/uam/build.sh build/nx` once (the on-console shader compiler), then
   `tools/switch/build_nro.sh` builds `build/nx/nxout/sm3dl.nro` in devkitPro's devkitA64 Docker image.
5. Optional, so a new SD card does not compile shaders (about 0.6 s each, the object unseen
   meanwhile): `tools/shaders/mkpack_records.sh <records> <vertex shader folder>` builds
   `build/nx/shaders.pack` from fragment configuration records (each Switch run folder's
   `fs_new.bin`, or the probe's `MSR_FS_DUMP` file) and the vertex shaders in
   `sdmc:/switch/sm3dl/shadercache4`; build again to put it in the NRO. The pack is made from game
   data: it goes into your own NRO, never the repository.

`rig/` drives a console on the LAN (sys-botbase, FTP, nxlink) for tests; its settings go in
`rig/rig.env`, which is never committed.

### Native Windows x64 debug build

The Windows build uses Vulkan for PICA vertex shading, fragment shading, and rasterization. Its resizable Win32 window defaults to a single screen, with the course HUD over gameplay. File selection, dialogs, and the pause menu show the touch screen automatically. It runs directly on Windows without WSL or virtualization.

Install native Windows Python, Capstone 5.0.3 (`python -m pip install capstone==5.0.3`), the MSYS2 UCRT64 GCC toolchain, and the Vulkan SDK with shaderc. Set `VULKAN_SDK` or pass `--vulkan-sdk` to the builder. Supply an existing Switch install directory containing `code.bin`, `exheader.bin`, and `romfs.bin` from the supported USA Rev 1 game. You can also produce those files with `tools/extract_3ds.py` from your own decrypted dump. The builder reads the game files in place and generates the native code locally.

```powershell
python tools/build_windows.py --data 'D:\sm3dl-files' --cc 'C:\msys64\ucrt64\bin\gcc.exe'
.\build\windows\sm3dl.exe 'D:\sm3dl-files' '.\build\windows\play'
```

Use **WASD** for the Circle Pad, the arrows for the D-pad in solo play, **M** to jump, **K** for 3DS A, **N** to run, **I** for 3DS X, **Q/E** for L/R, **Enter** for Start, and **Backspace** for Select. Press **F2** to toggle the stacked two-screen layout. Hold **Tab** or hold the right stick clicked on an XInput controller to reveal the touch screen, then click it with the mouse. On XInput controllers, buttons follow their positions on the 3DS.

The second argument is a separate output folder for Windows saves and `receipt.txt`. The receipt identifies the Vulkan device and records hardware draws and software fallbacks. Set `MSR_VULKAN_DEVICE` to part of the adapter name to select it explicitly, or set `MSR_RENDERER=cpu` to use the reference software renderer. Set `MSR_LOG=1` for detailed logging. To use the PC probe’s scripted input and frame captures, pass `--headless` before the two paths and set `MSR_RENDERER=vulkan` to keep hardware rendering enabled.

#### World 1-1 two-player test on Windows

Run `Play-W1-1-2P.cmd "D:\sm3dl-files"` from the checkout. The launcher advances through startup and enters World 1-1 with a new test profile under `build\windows\coop-w1-1`. Move Mario with **WASD** and Luigi with the **arrow keys**. Both players share **M** for jump, **N** for run, and the remaining buttons. They use Mario’s course camera and can climb the same tree independently.

## Credits and license

MIT (see [LICENSE](LICENSE)); third-party parts are listed in [NOTICE.md](NOTICE.md). MSR-nx by
FurryLilManChild is the base.

- **HD textures:** *Super Mario 3D Land 4K* by **HenrikoMagnifico**
  (<https://www.henrikomagnifico.com/super-mario-3d-land-hd>), included in the release in converted form with the
  author's permission. The pack is HenrikoMagnifico's work and is not covered by this project's MIT licence.
- **Installer design:** SwitchWakerHD's installers by centollOS ([centollOS/SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD)).
- **Switch tools:** devkitPro (devkitA64, libnx, deko3d, switch-tools, uam), downloaded at fixed versions from
  devkitPro's server when you build. Super Mario 3D Land is a trademark of Nintendo. This project is not
affiliated with Nintendo and contains no game data.
