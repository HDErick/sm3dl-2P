# Third-party notices

SM3DL-nx is a fork of [MSR-nx](https://github.com/FurryLilManChild/MSR-nx) (FurryLilManChild, MIT):
the runtime, renderer, code generator and tools come from it. See LICENSE.

sm3dl.nro is built with these, each under its own license:

| Part | Used for | License |
| --- | --- | --- |
| [libnx](https://github.com/switchbrew/libnx) (switchbrew) | Switch system calls and services | ISC |
| [deko3d](https://github.com/devkitPro/deko3d) (fincs) | the renderer's GPU interface | zlib |
| [uam](https://github.com/devkitPro/uam) (devkitPro), commit 5a5afc2 | compiling missing shaders on the Switch | zlib; its parts imported from Mesa are MIT |
| [pl_mpeg](https://github.com/phoboslab/pl_mpeg) (Dominic Szablewski), unmodified in `runtime/switch/thorhax_intro/pl_mpeg.h` | decoding the intro video | MIT |
| [FreeType](https://freetype.org/) | the port menu's text (the Switch's system font) | FreeType License (FTL) |
| [HarfBuzz](https://github.com/harfbuzz/harfbuzz) | used by FreeType | Old MIT |
| [libpng](http://www.libpng.org/pub/png/libpng.html) | used by FreeType | libpng license |
| [bzip2](https://sourceware.org/bzip2/) | used by FreeType | bzip2 license (BSD style) |
| [zlib](https://zlib.net/) | used by FreeType and libpng | zlib |
| devkitA64's newlib and libstdc++ | C and C++ runtime | their own licenses, shipped with devkitPro |

Read as reference while writing our own code (no code copied):

| Project | What it helped with | License |
| --- | --- | --- |
| [fearkov/zakuro](https://github.com/fearkov/zakuro) | 3DS service and GPU behaviour | MIT |
| [gminustwo/msr2ds](https://github.com/gminustwo/msr2ds) | Samus Returns function discovery (its analysis cross-checked ours) | GPL-2.0-or-later |
| [JohnUzoka/TriAevum-Switch](https://github.com/JohnUzoka/TriAevum-Switch) | 3DS to Switch porting lessons, deko3d shader approach | GPL-3.0-or-later |
| [3dbrew](https://www.3dbrew.org/) | 3DS hardware and service documentation | wiki |

The game itself (code and data) is Nintendo's and is not included: every user supplies their own dump.

The release also carries, and the installer downloads:

| Part | Used for | Terms |
| --- | --- | --- |
| *Super Mario 3D Land 4K* 1.2.0b (1080p) by [HenrikoMagnifico](https://www.henrikomagnifico.com/super-mario-3d-land-hd), converted by `tools/texpack.py` (`sm3dl_textures.pak`) | the HD textures | the author's work, included with the author's permission; not under this project's license |
| [python-build-standalone](https://github.com/astral-sh/python-build-standalone) (Astral), with capstone, numpy and Pillow | the installer's own Python | PSF and their own licenses |
| [Avalonia](https://avaloniaui.net/) | the installer's window | MIT |
