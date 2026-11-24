# Thorhax intro

The short video Thorhax ports show at startup. The port loads behind it. The first 3 seconds cannot be skipped; after
that any button (A, B, X, Y, +, -, L, R, ZL, ZR) ends it, and - and + held together end it at any time. There is no
setting to turn it off (test runs: a file `intro_off.txt` in the game folder).

| File | Contents |
|---|---|
| `thorhax_intro.h`, `thorhax_intro.cpp` | The player: a decode thread on core 1 and a player thread on core 2, frames shown at the audio clock on a linear libnx framebuffer, the sound through audout |
| `thorhax_intro.mpg`, `thorhax_intro.pcm` | The video (MPEG-1, 1280x720) and its sound (raw 48 kHz stereo s16), linked into the executable |
| `make_intro.sh` | Makes both from a source video with FFmpeg |
| `pl_mpeg.h`, `pl_mpeg_impl.cpp` | [pl_mpeg](https://github.com/phoboslab/pl_mpeg) (MIT, unmodified), the MPEG-1 decoder |

## How it fits this port

`main_nx.c` calls `thorhax_intro_start()` before the renderer is made. Until `thorhax_intro_playing()` is 0:

- the deko3d swapchain is not made (the window is the intro's) and nothing is presented;
- audout is not opened for the game's sound;
- no buttons, sticks or touches reach the game or the port menu (afterwards not before all buttons are released);
- the game starts and is held just before its first picture or sound (the port menu's pause, so its clock stops too);
  the game files are read into memory meanwhile.

`tools/switch/nxbuild.sh` compiles it and gives the player the folder's path (`THORHAX_INTRO_DIR`) for the two
`.incbin` lines.
