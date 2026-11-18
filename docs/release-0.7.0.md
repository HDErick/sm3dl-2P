Source only, as before: the game's code is generated from your own dump, so there is no NRO here (see the README's Install and Building sections).

## New since 0.6.0

A speed release. In the test scene the game's core went from 42% to 34% busy, and the GPU does far less wasted work.

- **Lighting table sets keep their images.** The game loads other lighting tables for other materials many times inside a frame; the renderer uploaded the whole table image (51 KB) between two full barriers at every change, about 19000 times per 5 seconds. Each distinct set now has an image of its own (32 kept, found by a hash of the rows written) and is only bound: 0 uploads in steady play, barriers down from about 40500 to 2400 per 5 seconds, and the screen output's wait for the GPU from 4.3 s to 1.6 s per 5 seconds.
- **Descriptor sets are kept for good** in a hashed table instead of 16 per piece of the dynamic area: a draw's descriptors 6.5 -> 0.7 microseconds.
- **Command lists:** whole commands of lighting table words (half of all command words), vertex float uniform words and plain registers run in short loops; table values come from tables instead of two divisions a word. About a third less time reading command lists.

**For development**
- Receipt: lighting table sets uploaded and bound, command words by kind.
- `gpu_profile.txt` (a second to start at) in the game folder times 20000 draws one by one.
- (Corrected later: the receipt's "GPU time: draws" is the GPU's time in the draws; it looked independent of the resolution because of the per-draw overhead this release removes.)

## Measured
- 3x holds 60 pictures a second inside a course now, not on the World map; 2.5x with automatic resolution stays the default.

## Not yet confirmed
- As in 0.6.0: the castle fire rooms and the binoculars at full zoom have not been measured with these changes; boss fights and worlds beyond World 1 in real play.
