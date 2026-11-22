Source only, as before: the game's code is generated from your own dump, so there is no NRO here (see the README's Install and Building sections).

## New since 0.7.1

**Fixes**
- **Black screen after many course starts.** The game starts a loader thread at every course start, restart after a lost life, and exit; the scheduler never gave an ended thread's slot back, so after about 30 of them the next course never loaded and both screens stayed black (and every ended thread kept its 8 MB host stack). Ended threads now leave and their slots are taken again. Checked with 42 lost lives in a row on an airship.
- **Special World 8's map at 22 pictures a second.** Its sparkles are hundreds of draws of one kind, and matching them for the in-between pictures took about 35 ms a frame. The matching is now 3.4 times faster with exactly the same result (in-between pictures byte-equal before and after on test captures): the map runs at 60.

**In-between pictures (60 fps)**
- Many fixes found in World 1-3 and the title demo: rotations blended as rotations (also with a size per axis: the piranha plant's shadow), texture scrolls that start over (the waterfall's layers, of any scale), particle batches, swapped meshes (the plant opening its mouth), scenery no longer left out because of other objects' leftovers, sliding small values. Faults reported earlier (waterfall flash, plant shadow, landing smoke) are gone on the console.
- The "TOO BAD!" screen runs at 60; the earlier "made but not shown" counts came from saving a test burst.

**Without the touch screen (single screen)**
- Left stick click: on the World map the Mario/Luigi button; on the file select a file's screen (Copy with X, Erase with Y; the game still asks); in the World 3 Toad House photo album, Save to SD Card. Single screen now shows a file's screen and the list to copy onto by themselves.
- The album's photos are saved: the 3DS's SD card is the folder `sdmc:/switch/sm3dl/3ds_sd/` (DCIM/100NIN03: a JPEG and a 3D MPO).
- A bottom-screen flash when entering some courses (taken for the file select) is gone.

**Controls**
- Right stick camera: up and down the other way round (up looks up); left and right as before.

**Tested**
- Every course of Worlds 1-8, the final castle and Special Worlds 1-8 (with their castles, airships and the crown course) was entered and played on the console with a finished save: 30 game frames a second shown at 60, no errors.

**Test options (developers)**
- The receipt lists every game thread and what it waits on when the game is closed; `quit_dump.txt` in the game folder adds words of game memory. Probe: `MSR_INTERP_BENCH=N` times the in-between matching.

## Not yet confirmed
- Boss fights in real play (the scripted test only reaches their rooms' doors), StreetPass.
