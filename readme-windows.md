# Build SM3DL-nx on Windows x64

The build runs natively on 64-bit Windows without WSL or virtualization. It uses Vulkan for vertex shading, fragment shading, and rasterization.

## 1. Install the build tools

- Install native Windows Python 3. The build has been tested with Python 3.12 x64. [Python for Windows](https://www.python.org/downloads/windows/)
- Install MSYS2 and open its **UCRT64** terminal. [MSYS2 installation guide](https://www.msys2.org/#installation)
- Install the Windows x64 Vulkan SDK with shaderc. The SDK directory should contain `Bin\glslc.exe`, `Bin\shaderc_shared.dll`, `Lib\shaderc_shared.lib`, and `Lib\vulkan-1.lib`. For hardware rendering, use a graphics driver that supports Vulkan 1.3. [Vulkan SDK downloads](https://vulkan.lunarg.com/sdk/home#windows)

In the MSYS2 UCRT64 terminal, install GCC. [MSYS2 GCC package](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-gcc)

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc
```

Open PowerShell in the repository root and install Capstone with the same Python you will use to build.

```powershell
python -m pip install capstone==5.0.3
```

## 2. Prepare the game files

Use your own **Super Mario 3D Land (USA, Rev 1)** data. The build checks `code.bin`, `exheader.bin`, and `romfs.bin` against that exact version. If you already have a Switch port folder with those three files, set `$GameData` to that folder.

```powershell
$GameData = 'D:\sm3dl-files'
```

To extract the files from your own decrypted cartridge dump, run the following from the repository root. Replace the dump path with yours.

```powershell
python .\tools\extract_3ds.py 'D:\dumps\Super Mario 3D Land (USA).3ds' $GameData
```

## 3. Build

Run this from the repository root in PowerShell. Replace the compiler path if you installed MSYS2 elsewhere.

```powershell
python .\tools\build_windows.py --data $GameData --cc 'C:\msys64\ucrt64\bin\gcc.exe'
```

The builder uses `VULKAN_SDK` to find the SDK. If that variable is missing or points to another installation, add `--vulkan-sdk 'C:\VulkanSDK\1.4.363.1'` to the command and substitute your installed SDK path.

The first build translates game code into C, compiles the shaders, and creates `build\windows\sm3dl.exe`. By default it compiles an optimized build for play testing. Add `--debug` to compile game code at `-O1` with the function-entry trace that crash reports print. Each kind of build keeps its own object folder, so switching between them does not recompile everything. Keep `shaderc_shared.dll` beside the executable. Close the game and rerun the same command to rebuild after source changes.

## 4. Run

```powershell
# Title screen with player choice
.\build\windows\sm3dl.exe $GameData '.\build\windows\play'

# Separate test profile with 2 Players highlighted
.\Play-W1-1-2P.cmd "$GameData"

# Co-op flagpole tests
.\Play-World-8-Flagpole-2P.cmd "$GameData"
.\Play-Crown-Flagpole-2P.cmd "$GameData"
```

After selecting a save file, choose **1 player** or **2 Players**. Click an option, or highlight it with the arrow keys, D-pad, or left stick and confirm with **Enter**, **K**, or the controller's 3DS A button. **Esc**, **Space**, or the controller's 3DS B button returns to the file list.

The flagpole launchers boot both players beside the pole after Bowser's defeat in World 8 or at the end of Special 8-Crown. In the World 8 test, Peach's post-fight scene plays before you regain control. Clear the flagpole to watch the ending and credits. Every launch starts a fresh test profile under `build\windows\coop-final-flagpole`.

The second argument to `sm3dl.exe` is where it writes saves and `receipt.txt`. The co-op launcher starts the game in a new run folder under `build\windows\coop-w1-1` (the name is historical), starting from a copy of your solo save (`build\windows\play\save`), or from the test save in `build\windows\course-test` if there is no solo save. When you use this launcher, progress stays in that run folder. The second player joins on the world map and in every course you enter from it, as the other brother: Luigi, or Mario when Luigi is the one picked on the world map; scenes that budget less memory (some world maps) get 2 MB more for his models. In courses the camera keeps both players in frame: it aims halfway between them and pulls back as they spread out. Past about 1550 units apart it gives way to following whichever player is further along (into the screen), switching only when the other one leads by a clear margin. A player left far behind or fallen far below is brought beside the leader after a moment. Set `$env:MSR_COOP_CAMERA = 'leader'` before launching to follow the leader only, or `'mario'` to keep the game's camera on Mario. Each brother speaks with his own voice: both voice banks are loaded in courses, and Luigi's voice is used only for the player who is Luigi. The game's voice channel is opened to four voices at a time, so both brothers can be heard when they jump together. Either player's extra power-up goes to the item reserve on the bottom screen, decided by that player's own power-up. A question block or item brick with a power-up gives a second one a moment later from the same block, and the two drift apart in the air, across the screen, so each brother can take one (coins, 1-Ups and poison mushrooms come once). Castle and airship intros show both brothers: in a castle Luigi walks in beside Mario, and on an airship he follows Mario from behind. On the world map Luigi stands and walks to Mario's left, in his own power-up. Each brother keeps his own power-up from course to course: Luigi's is saved for each save file in `CoopPlayerTwo.bin`, next to the game's `GameData.bin`, whenever the game saves. The game's own save file is not changed, so older saves still load; with no record for Luigi yet, he starts in Mario's power-up, as before. The camera follows the intro as in the solo game and frames both players once the course starts. A checkpoint flag shows the emblem of the brother who reached it. Either brother can walk a tightrope. A brother with a Super Star who goes down loses the star, and its music stops. The lives counter shows no head, since the lives are shared. Both players share Mario's camera and can climb the same tree independently. Both can bounce on the same note block at once. Either player can enter a pipe or warp box first. A living teammate has five seconds to join once the first player is inside. When time runs out, the face icon of the late player moves across the screen to the entrance as they are brought into the ride. Lives are shared: every death costs a life from the counter on the bottom screen. A player who dies while the other is still up is only down, with no "Too Bad": the camera moves to the player still up, and 10 seconds later the downed player comes back beside them, big (Super Mario or Super Luigi) whatever form they died in. When both are down, the game plays its usual "Too Bad" and restarts the course with both players.

Use **WASD** for Mario, **Space** to jump, and **Shift** to run. In co-op, the **arrow keys** move Luigi, and both players share the other buttons. In solo play, the arrows are the D-pad. **K** maps to 3DS A, **I** to 3DS X, **Q/E** to L/R, **Enter** to Start, and **Backspace** to Select. XInput controller buttons follow the 3DS button positions.

The game runs at the 3DS's own 30 fps, and the window title shows the frame rate. The game defaults to a single-screen view and shows the touch screen automatically for file selection, dialogs, and the pause menu. Press **F2** for stacked screens. Hold **Tab** or hold the right stick clicked on an XInput controller to reveal the touch screen, then click it with the mouse.

## Debugging

- Check `receipt.txt` for the selected Vulkan device, hardware draws, and software fallbacks. Every 600 VBlanks it also prints a `pacing:` line: how far the game fell behind real time and any hitches (such as loading) whose time was dropped. Normal play stays at 1x speed.
- To measure speed headroom, set `$env:MSR_UNPACED = '1'` before launch. The game then runs as fast as the PC allows, so leave it unset for normal play.
- For co-op tracing, set `$env:MSR_COOP_TRACE = '1'`: the receipt then lists the course's note blocks and pipes, each second's player positions, and which player each object binds. With tracing on, `MSR_COOP_GOTO` (`second,x,y,z[,who]`, several separated by `;`, `who` 1 for Mario, 2 for Luigi) moves the players and `MSR_COOP_HOLD` (`from,to,buttons` in hex, several separated by `;`, menus included) holds 3DS buttons, and `MSR_COOP_STICK` (`from,to,x,y,who`, x and y from -156 to 156) holds a player's circle pad, for scripted tests. `MSR_COOP_ENTER_W1_1=1` presses through the menus into World 1-1 as the launcher once did (about 75 s with the test save), `MSR_COOP_SHOT` (seconds separated by `,`) saves both screens as `coop_<second>.png` and `coop_<second>_bottom.png` in `MSR_COOP_SHOT_DIR` (only the top screen while `MSR_COOP_ENTER_W1_1` fast-forwards, which is how the world map is shot), and `MSR_COOP_CAMTEST=second` makes Luigi the scene's player one from that second on, `MSR_COOP_P1LOG=second` lists who asked for player one over the second before, and `MSR_COOP_P1SWAP` (return addresses in hex) gives those callers Luigi instead.
- To select a GPU, set `$env:MSR_VULKAN_DEVICE = 'Arc'` before launch, substituting part of your adapter name.
- To compare with software rendering, set `$env:MSR_RENDERER = 'cpu'` and launch `sm3dl.exe` directly. The co-op launcher explicitly selects Vulkan.
- For detailed logging, set `$env:MSR_LOG = '1'`. For scripted input and frame captures, pass `--headless` before the two paths and set `$env:MSR_RENDERER = 'vulkan'` to use hardware rendering.
