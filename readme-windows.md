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
# Solo
.\build\windows\sm3dl.exe $GameData '.\build\windows\play'

# Co-op (starts on the world map)
.\Play-W1-1-2P.cmd "$GameData"
```

The second argument to `sm3dl.exe` is where it writes saves and `receipt.txt`. The co-op launcher starts the game normally, with both players on the world map, in a new run folder under `build\windows\coop-w1-1` (the name is historical), starting from a copy of your solo save (`build\windows\play\save`), or from the test save in `build\windows\course-test` if there is no solo save. Co-op progress stays in the run folder and never changes the solo save. Luigi joins on the world map and in every course you enter from it; scenes that budget less memory (some world maps) get 2 MB more for his models. Both players share Mario's camera and can climb the same tree independently. Both can bounce on the same note block at once. Either player can enter a pipe: once the one who went in comes out at the other end, the other player is put down beside them, as in Super Mario 3D World.

Use **WASD** for Mario, **Space** to jump, and **Shift** to run. In co-op, the **arrow keys** move Luigi, and both players share the other buttons. In solo play, the arrows are the D-pad. **K** maps to 3DS A, **I** to 3DS X, **Q/E** to L/R, **Enter** to Start, and **Backspace** to Select. XInput controller buttons follow the 3DS button positions.

The game runs at the 3DS's own 30 fps, and the window title shows the frame rate. The game defaults to a single-screen view and shows the touch screen automatically for file selection, dialogs, and the pause menu. Press **F2** for stacked screens. Hold **Tab** or hold the right stick clicked on an XInput controller to reveal the touch screen, then click it with the mouse.

## Debugging

- Check `receipt.txt` for the selected Vulkan device, hardware draws, and software fallbacks. Every 600 VBlanks it also prints a `pacing:` line: how far the game fell behind real time and any hitches (such as loading) whose time was dropped. Normal play stays at 1x speed.
- To measure speed headroom, set `$env:MSR_UNPACED = '1'` before launch. The game then runs as fast as the PC allows, so leave it unset for normal play.
- For co-op tracing, set `$env:MSR_COOP_TRACE = '1'`: the receipt then lists the course's note blocks and pipes, each second's player positions, and which player each object binds. With tracing on, `MSR_COOP_GOTO` (`second,x,y,z[,who]`, several separated by `;`, `who` 1 for Mario, 2 for Luigi) moves the players and `MSR_COOP_HOLD` (`from,to,buttons` in hex, several separated by `;`, menus included) holds 3DS buttons, for scripted tests.
- To select a GPU, set `$env:MSR_VULKAN_DEVICE = 'Arc'` before launch, substituting part of your adapter name.
- To compare with software rendering, set `$env:MSR_RENDERER = 'cpu'` and launch `sm3dl.exe` directly. The co-op launcher explicitly selects Vulkan.
- For detailed logging, set `$env:MSR_LOG = '1'`. For scripted input and frame captures, pass `--headless` before the two paths and set `$env:MSR_RENDERER = 'vulkan'` to use hardware rendering.
