Source only, as before: the game's code is generated from your own dump, so there is no NRO here (see the README's Install and Building sections).

## New since 0.7.0

**Fix**
- **In-between pictures made and not shown.** The game shows its top pictures from three buffers in turn and, in some rhythms, shows a picture a frame after drawing it. The single in-between slot then already held the next frame's picture, and for as long as the rhythm lasted none was shown: 30 pictures a second with every picture counted late (seen at 3x: 150 made, 0 shown, for 15 seconds). Each top buffer now has an in-between slot of its own, given up when the game draws that buffer again; six large top pictures are kept instead of four. It could not be triggered on demand (one run in three before, none in five after); the receipt's "no in-between picture for ..." lines give the reason if it comes back.

**Automatic resolution**
- A step up was allowed only if the GPU's busy share times the pixel ratio (1.44 from 2.5x to 3x) stayed under 65%, so after a step down the size did not come back above 45% busy. How the GPU's time grows with the size is now measured at each change (1.17 to 1.25 seen) and the limit is 85%.
- With the fix above, fixed 3x holds 60 pictures a second through the test run, the World map included (0.7.0's note that it does not hold on the map was this bug). The default stays 2.5x.

**Correction to the 0.7.0 notes**
- The receipt's "GPU time: draws" is the GPU's time in the game's draws (every command list is marked at its start and end). It looked independent of the resolution because of the per-draw overhead 0.7.0 removed.

## Not yet confirmed
- The castle fire rooms and the binoculars at full zoom have not been measured with this week's changes; boss fights and worlds beyond World 1 in real play.
