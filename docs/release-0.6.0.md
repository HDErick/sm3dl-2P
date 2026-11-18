Source only, as before: the game's code is generated from your own dump, so there is no NRO here (see the README's Install and Building sections).

## New since 0.5.0

**Speed**
- **In-between pictures on a thread of their own** (60 fps): the picture between two of the game's frames was drawn on the game's core and held it for 5 to 7 ms of every frame. It is now handed to a thread on core 2 after the frame's last GPU command; the game's commands wait for it only if it is still being drawn. In the test scene the game's core went from 63% to 41% busy. `interp_sync.txt` in the game folder keeps the old way for comparisons.
- **The right-eye picture is no longer built:** the game drew and transferred its right-eye image every frame with the 3D slider at 0. Its pass in the frame draw is jumped over (`right_eye.txt` keeps it). About 12% less work on the game's core, much more with the binoculars.
- **While the game's core is full**, in-between pictures are left out until the load is down again, so sound and game speed hold.
- **Renderer:** texture descriptor sets are reused; in-between matching looks only at the registers a draw uses; a texture is decoded again only when a write overlaps its own bytes, not its 4 KB pages.

**Fixes**
- **Scroll shimmer** at 60 fps: draws whose rotation turned far keep the new frame's rotation and take only the place halfway.
- **Fire in the castles** at 60 fps: flames drawn as squares of four animation cells, and flames halfway between two torches. A small value that jumps (an animation sheet's cell) and a particle's place that jumps now stay as in the new frame.
- **The World map's item** sits inside its item box in widescreen.
- **One scrambled picture** at a change of the automatic resolution.
- In-between pictures were dropped in normal play whenever many new draws appeared at once.

**New**
- The port menu in a red quick-menu look, with pages.

**For development**
- Receipt meters: command lists, matching, draw records, renderer draw phases, the in-between thread, GX time during which another game thread was ready, repeated texture decodes by texture.
- Frame capture spans a whole frame with in-between pictures; probe: texture addresses in the draw log, the top target saved at each display transfer, stack logs for command lists and the world camera.

## Not yet confirmed
- The castle fire rooms and the binoculars at full zoom have not been measured with the in-between thread.
- The scrambled-picture fix at the goal pole was not seen again but not confirmed either.
- "Fire seen through walls" beyond the misplaced flames; music stutter when leaving the binoculars.
- Boss fights, and worlds beyond World 1 in real play.
