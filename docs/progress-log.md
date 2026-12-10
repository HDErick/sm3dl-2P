# SM3DL-nx progress log (newest first)

MSR-nx's own log is kept as docs/msr-progress-log.md for reference.

Commit hashes quoted in entries before release 0.8.0 (2026-11-22) are from before the history was
rewritten to change the commits' author details; those commits are on the branch under new hashes.

## 2026-12-10 (night): Windows co-op: Luigi's own power-up (intros, courses, saved); both brothers on the world map

- Asked (user): in the new intros Luigi had Mario's power-up, not his own; Luigi's power-up should
  be saved like Mario's without making older saves invalid; both players on the world map, Luigi
  to Mario's left.
- Where the form lives: the game data (0x2913C4) holds a 0x60-byte record per save file (base +4,
  current file +8), byte +6 player one's form, set from the course status by 0x25B390 and reset
  by 0x25B5C8. The course status (0x25BB58) keeps the form at +4 (valid while +0x20 is set):
  0x257368 copies player one's form there at a course's end, 0x176B90 resets it on a miss,
  0x25B608 clears the status. 0x25B784 reads the start form (status, else record).
- Player two's: pre-patches at those six places keep his own status form and a record per save
  file. They are written to save/CoopPlayerTwo.bin ("SM3DLP2F" and 8 bytes, 0xFF for none) when
  the game closes GameData.bin after writing it (hle_fs_cfg.c calls msr_save_written).
  GameData.bin itself is never changed, so old saves keep loading. With no record, Luigi starts in
  player one's form, as before. Applied: in a course at 0x27381C, which gives player one his start
  form ([data +0x40]: +4 the form, +0x10 the change request), now done for player two as well.
  In an intro, the demo player's constructor form (+0x80) of the second DemoPlayer.
- World map: the course select player (0x40 bytes, scene +0x40) builds its model in its init
  0x188DA8. In co-op a second one is made there: a copy taken before the init, inited with
  0x277CE4 answering the other brother and 0x25B784 his form. Every frame its model takes player
  one's model's pose (+0x14: position +4, rotation in degrees +0x10), 90 units to the left.
  0x133E60, the model's control, is the hook. Every action player one's model starts (0x27F23C) is
  started on it too. Before player one's entrance (his model's +0x59 set, no animation) it waits
  out of view.
- Player two's archives on the map: player one's archives (his forms and silhouettes) are kept
  from boot. A course loads player two's on demand into its own holder, the last in the holder
  ring (0x243270, 0x29111C, then 0x290B10 with r0 the ring). The map has no holder of that kind.
  The search runs past the ring's live entries: the slot after them is null on a first visit
  (crash at 0x290B24) and a freed holder (the last course's) later (jump to 0). While the map's
  player two is built, a holder outside the ring is replaced with the ring's last, the scene's own.
- Tried and dropped: the boot holder for those archives. Loading them there late gave noise
  textures in the next course, since their video memory went with the map. Registering player
  two's whole set at boot beside player one's (after 0x102058) ran out of that heap: a Break in
  the allocator 0x2933C8.
- The "flat orange" tanooki Luigi of the first intro test was the suit itself: zoomed shots show
  face, gloves and tail textured.
- MSR_COOP_SHOT also saves the top screen while the boot is fast-forwarded (frames that are not
  one flat color), for world map shots.
- Evidence (test save, MSR_COOP_ENTER_W1_1):
  - CoopPlayerTwo.bin with 3s: "world map with both brothers (... power-up 3)". Shots at 67 to
    72 s: no Luigi until Mario's entrance, then tanooki Luigi at his left, walking with him to the
    1-1 node.
  - 1-1: "player two starts with power-up 3", textured tanooki Luigi beside Mario at 86 s.
  - Swap "1 7": "castle intro with both brothers", tanooki Luigi at the gate.
  - With 2s, fire Luigi.
  - Both placed at 1-1's goal pole (10425, 500, -14850) at 86 s, with 2s: "power-up at the
    course's end: 2", the map again with fire Luigi, "power-ups saved (files 2 2 2)" with
    GameData.bin.
  - With 0xFF in every slot: Luigi as Mario (0), saved as 00 FF FF ..., only the open file's slot.

## 2026-12-10 (evening): Windows co-op: power-ups split from one block; both brothers in castle and airship intros

- Asked (user): power-ups from a block should come from the same place and split in the air;
  castle and airship intros should show both players (Luigi beside Mario in castles, behind him
  on airships, following Mario's scripted movement).
- Power-ups: the second power-up is no longer moved beside the first when it appears. Every
  item's appear goes through 0x2805B0 (pre-patch: r0 the item), which tells which items the block
  gave. From 0.15 s after the second one appears, the two are moved apart over 0.35 s (eased), 80
  units each, across the camera's horizontal view, from where the game puts them.
- Intros: a castle's or airship's start event plays a demo stage whose player is a model of its
  own, DemoPlayer (0x94 bytes, vtable 0x3CA050, built by 0x15ADEC from the demo setup 0x194C84),
  not the course's player. Its init 0x15A9D0 reads the action names into +4 (count +8), sets the
  placement matrix at +0xC and builds the model (+0x3C, 0x161C2C) from the brother's resource
  tables (0x2605F8, 0x260618, both asking 0x277CE4). The demo then calls slot 0 (0x15AD34: the
  model to the matrix), slot 2 (0x15A86C: an action) and slot 1 (0x15AD00: appear, as the course
  starts). In co-op, for the actions DemoCourseStartFortress and DemoCourseStartCastleBig (castles)
  and DemoCourseStartShip (every airship, from the demo stages' StageData), a second DemoPlayer is
  made: a copy of the first taken before its init (allocated with 0x2932A8), inited with 0x277CE4
  answering the other brother (pre-patch at 0x277CE4), and given every call the first gets, its
  matrix moved 85 units along the first player's x axis (castles) or 130 back along his facing
  (airships). The walk, the jump into the airship's cannon and the hiding all come from the
  actions, so player two follows player one's movement.
- The co-op camera framed both players during the airship intro too and pulled its camera into
  the ground (the shots were brown). It now leaves the camera alone while a start intro plays
  (DemoCourseStart..., from the init to slot 1, at most 30 s). A course also makes a
  DemoGameOver demo player that waits unused; it does not count.
- Evidence: the block on World 1-1 (both players placed by it, A at 86 s): "second power-up from
  the block at 86.25s", shots at 87 s (one leaf rising from the block, the second moving off) and
  88 s (the two landing apart). World swaps "1 7" (KoopaFirstStage) and "5 7" ("castle intro with
  both brothers"): Luigi beside Mario at the gate, both run through it before the doors close.
  "2 7" (BattleShipKillerStage) and "6 7" ("airship intro with both brothers"): Luigi behind Mario
  by the cannon, Mario jumps in with Luigi right behind, the course starts with both on the deck;
  with the co-op camera the intro had been ground until 82 s, now it shows the cannon, Toad and
  the airship. World 1-1 runs as before (its only demo player is DemoGameOver; camera framing
  both at 88 s). World swaps "8 7" and "9 7" stop with a Break (lr 0x2F17BC) at 72 s, during
  the course load and before any demo player is made; a World 8 course ("8 0") loads. Not looked
  into.

## 2026-12-10 (afternoon): Windows co-op: tightropes for player two; a downed player's star

- Asked (user): with a Super Star, Luigi falling into a pit kept the star music playing; player
  two could not walk on tightropes (World 1-1).
- Tightropes (Rope, vtable 0x3D21D4): every frame the rope's movement 0x26DF00 (vtable +0x1C)
  sets the point its two sensors follow (+0x90) to the place on the rope nearest player one
  (0x27A5C4 into 0x2778A8, start r5, end +0x6C). A player gets on when the foot sensor ("Foot")
  meets the bind sensor (type 0xC): the contact handler 0x130430 lists it (0x1B46A8), the binder
  0x376DAC sends 0x37 then 0x38, and the rope's handler 0x2D8570 binds the sender (0x2D9244,
  through the patched bind helper 0x2786A4). With player one away the sensors sat at his end of
  the rope, so player two's foot never met them and he fell through. Pre-patch at 0x26DF14: the
  point follows the player nearer the rope's span. The rope's landing check and bind also read
  player one's velocity (0x2D1948; pre-patch at 0x2D1954 for the callers 0x2D85C8 and 0x2D9268):
  the touching player's now.
- Found by traces: messages to the rope (Mario 0x37 and 0x38 at the landing, Luigi only 0x1D and
  0x13), the binder's candidates (none for Luigi), the Foot sensor's contacts and the sensor
  positions (x following Mario's).
- Star: each player has a star part (vtable 0x3CFCBC, created at 0x1AB594; its +8 is the player's
  [data +0x18]); the player's update (0x309008, through 0x3092E8) runs its frame 0x19F674, which
  counts +0x1C down while +0x19, stops the star music at 15 (if +0x18) and ends the star at 0; the
  game cuts it short only for its own miss (state 6). A co-op player who is down never gets there.
  Now when a player goes down (and each frame while down) the count is cut to 15: the music stops
  on the next frame and the star ends as it would. The part is found once per scene by a heap
  scan.
- Generator: pre-patches are skipped in Thumb functions. One found over ARM code at 0x130092 runs
  through 0x130430 and decoded it as Thumb, which made the patch check fail.
- Test switch: MSR_COOP_STICK=from,to,x,y,who holds a player's circle pad.
- Evidence (World 1-1, the rope from (550, -850, -5600) to (1650, -850, -5600)): each player
  placed on the block before it, the other away, the stick held right and A at 87 s. Before: Mario
  "bound by the object at 002D9260" and along the rope at y -850; Luigi at y -899 then in the
  water (-1173). After: Luigi "bound", at y -850 from 89 s (x 895, 1087, 1387), the shot shows him
  on the rope; Mario as before. A downed Luigi (pit at 89 s) keeps falling in the position log, so
  his update (and the star frame in it) runs while he is down.
- Not checked: the star itself. World 1-1 has no Super Star (no star block; its item pool has
  none, and a block forced to give one crashed in 0x2D0578), and calling the star's start
  (0x2CF81C, ending in 0x19F844) from a test hit a call through the part's +4 with a null target.

## 2026-12-10 (night, later): Windows co-op: reserve, double power-ups, checkpoint, lives icon

- Asked (user): the camera a little further apart; player two's power-ups reach the item reserve;
  power-up blocks give two power-ups in co-op, a moment apart and not on top of each other; the
  checkpoint flag shows the brother who reached it; the lives icon a 1-Up mushroom, or nothing.
- Camera: full framing to 1100 apart (was 900), gone by 1550 (1300), pulled back at most 1800
  (1400); a player is "lost" past 1800 (1500), still beyond the framing.
- Reserve: an item picked up asks 0x2259C8 (wrappers 0x2CEFA4, 0x2CF398, 0x2CFA0C, 0x2CFA40,
  0x2CFD2C, from the items at 0x11A134, 0x12D69C, 0x1579A8, 0x323504, 0x176FD8) whether it goes to
  the reserve, comparing it with player one's power-up (0x2708BC through 0x189158); the item then
  goes to the toucher (0x277D34 and the like, r5 the sender). Pre-patches at those calls note the
  sender's player; while the question runs the player-one getter answers that player. The reserve
  itself is [0x25BB58() +8] (0x176B54 sets it, clamped 0..6).
- Double power-ups: a question block's item part 0x146B68 (+0xC the block, +0x10 the item type,
  0x2D0578 the item by type from the scene's pool) and the item holder 0x186D68 (vtable 0x3CDF2C;
  item bricks, roulette blocks) make the item appear at the block plus a vector on the stack
  (+0x20 at 0x146BB8, +0x18 at 0x186DDC). In co-op the call is noted and run again 0.35 s later on
  the game thread, the vector moved 160 across the camera's view. Types 0x0D-0x17 only (KinokoSuper
  to SuperStar, by the names 0x277F00 maps). Found with a log at the items' shared appear 0x2805B0
  (the leaf of W1-1's block came from 0x146B68, not the holder).
- Checkpoint (RestartObj): the flag turns by proximity (its waiting state 0x3531B4); the passed
  state 0x35308C sets the FlagPattern frame by 0x277CE4. Pre-patch at 0x3530B4: the brother of the
  player nearer the flag then; kept by position for the scene, for the flag made again on a restart
  (0x121DA4, pre-patch at 0x121DE8). Its message handler (0x121E84) never sees the touch.
- Lives icon: the counters write "%c@%d" through 0x26C3CC (head 'S' Mario or 'T' Luigi, by
  0x1A5344 when -1). PictureFont20.bcfnt (Font.szs) has 25 glyphs: digits, +, x, crown, coin,
  star medal, outline, the heads, timer, L medal, P-wing, leaf, fire flower; no 1-Up mushroom. In
  co-op the head is a space (pre-patch at 0x26C3F4).
- Evidence (W1-1, MSR_COOP_TRACE runs): player two jumping into the leaf block (-50, -700, -6525):
  "second power-up from the block at 86.42s", two leaves side by side in the shot; player two
  placed on both: "Luigi picks up a power-up" twice, the bottom screen's reserve then holds a leaf
  and the lives read "x4" with no head. Checkpoint (2925, -170, -8100): reached by player two,
  "player 2: Luigi's emblem" and the green L flag in the shot; by player one, Mario's. Players
  1000 apart sideways: both positions framed (player two behind the block's bricks there).
- Not checked: the emblem after a restart from the checkpoint; the world map's counters (same
  setter); fire flowers, boomerangs and stars from blocks (same code paths).

## 2026-12-10 (late night): Windows co-op: both players in frame; separate voices

- Asked (user): a camera that keeps both brothers in frame up to a set distance; each player with
  his own voice (both had player one's).
- Camera: the course camera's frame data (0x140408 r1: +0x34 position, +0x40 look-at, rebuilt
  each frame) is moved from the leader to the point halfway between the players and pulled back
  along its line of sight until both fit (about 60 degrees across, 36 up, 220 units of edge;
  the spread along the line of sight too), at most 1400 more. Full up to 900 apart, gone by 1300,
  after which the leader camera works as before (the leader no longer changes while both are
  framed: its change would swing the game's camera). Eased; reset on a course change; off while
  a player is down or in a pipe. MSR_COOP_CAMERA=leader keeps the old camera, =mario the game's.
  Evidence (top-screen shots, World 1-1, Luigi put 385 and 785 to the side and 800 ahead and
  behind Mario): both in frame each time; the leader camera showed Mario alone at 785.
- Voices: every player voice (SePv..., player PLAYER_VOICE; parsed from the sound archive's
  INFO block) names Mario's bank BANK_PLAYER_VOICE_MR (0x3000000) only. Playing as Luigi, the
  switch 0x25DCC0 (from the world map's character toggle 0x1A4D68 and 0x1637F0) loads
  BANK_PLAYER_VOICE_LU (0x3000001) through the sound heaps ([0x268E5C() +0x14], vtable 0x3D0E78,
  load 0x1DF520) and installs the start info 0x41E270 (vtable 0x3D1894; Mario's 0x3E2700 does
  nothing) at the heaps' +0x18 and [manager +0x28] +0x14. Its method 0x3448C8, run on the sound
  thread as each sound starts (r1 its request), finds the sound's bank in the table 0x3A88CC
  (MR -> LU, DEMO -> DEMO_LU, ...) and gives the request a start info with the Luigi bank. The
  game's brother: [[manager +4] +0x20] is 0x2F5470 for Luigi, 0x2D2A3C for Mario.
- Now: in each course both banks are loaded (0x1DF520 for each; it skips one already in) and
  Luigi's start info installed; a pre-patch at 0x3448C8 lets it act only for the player who is
  Luigi. A request's +0x10 is its owner's sound keeper +0xD00 (the keeper: actor +0x5C0 for the
  first player, +0x5AC for the one made second), so the owner is known on the sound thread.
- Evidence: "both voice banks loaded" in each course run (and after a restart); jumping, the
  requests for SePvJumpS (0x10003AC) were Luigi's bank for player two, Mario's for player one.
- Heard by the user: one voice at a time, sometimes Mario's, sometimes Luigi's, never both when
  both jumped. Not bank swapping (each request gets its bank as it starts): the sound archive's
  player table gives PLAYER_VOICE room for one sound (PLAYER_GHOST_PLAYER_VOICE 1 too,
  PLAYER_PLAYER 4, ...), so a brother's voice cut off the other's.
- Fix: in co-op PLAYER_VOICE plays four sounds (two first; four at the user's request). The sound players are an array in the heap, 0x48
  bytes each, the first word their limit (found by the archive's limits, 1, 6, 4, 12, 2, 10, ...;
  at 0x15E666C4 in these runs); the limit is found once and set to 4 when a course loads.
- Evidence: audio recorded with MSR_WAV (32728 Hz), both players jumping at 80 s, compared over
  80.0-80.6 s with runs that gave both players Mario's or Luigi's bank: at limit 1 the split run
  matched the Luigi-only run exactly (Mario's voice dropped); at limit 2 it matched background
  plus both voices (RMS residual 366, against 4700 for Mario's voice and 6300 for Luigi's).
- Tried and dropped: a start info of our own giving player two's voices the ghost voice player
  (enable bit 1 with the player id at +8, +0xC, +0x10, +0x14, +0x18): never both voices, and one
  placement crashed. With room for more than one, a brother's voices in quick succession can
  overlap each other.
- Still to check by ear with Luigi picked on the world map (player two then speaks with Mario's
  bank).
- Probes used and removed: a sound-name log by keeper, a caller log of the is-Luigi check
  0x277CE4 (none at voice time; 0x26360C is Luigi's animation names), the voice loader at
  0x2D2A3C (a data loader, at boot), the requests reaching 0x3448C8, a heap scan and pokes of
  the voice limit, and the start-info experiments.

## 2026-12-10 (night): Windows co-op: shared lives, revival, restart

- Asked (user): shared lives; a player who dies while the other is alive comes back beside them
  after 10 s with no "Too Bad"; both dead plays the usual sequence; the camera goes to the living
  player. Lives are the counter on the bottom screen.
- Death test: the scene decides "player one died" through the player's +0x98 interface: slot 0x04
  (0x32B6AC, a count past 90) or slot 0x10 (0x26EAD0, whose code runs on into 0x26EAE4: is the
  current state a kind of type 0x3F3798 or of the pit death type 0x3F3700). The scene state that
  starts the miss is 0x3F1050 (set at 0x12413C, in the play state 0x123FEC). Pit deaths are state
  vtable 0x3CD8C8 and Goomba deaths 0x3CFBC4; the query covers both, for both players. It is asked
  only when a player's state object changes (the getter is hot); the getter hook now gets the CPU.
- Down, not out: while one player is dead and the other is not, the player-one getter hands every
  caller the living player, checked in the getter itself because the scene looks in the very frame
  of the death (the first try, per frame from the stick hook, was too late: the miss started).
- Revival: the player's state machine is [+0x98]+8; its +0 points at the current state's own part
  (state object +0xC), +4 at the next one. Writing the standing state (vtable 0x3CC450, recorded
  per player) +0xC to +4 makes the player change over on its next step; then the player is put
  beside the other one (0x2698A4). Seen: fall, land, stand. The nerve keeper setter 0x1BEE5C is a
  different machine (the player's states have no end method at slot 1: the first try crashed).
- Lives: the bottom screen showed x4 and x3 after a miss. Byte scans (4 to 3, two death runs
  against a run without one) and pokes in groups, read back from the bottom screen, found the
  counter; a debug-build watch on it found the game's own "lose a life", 0x138C38 (game data
  0x25BB48(0x2913C4()) +0x3E, s16, 0 to 1110; 0x138C7C adds). The display rereads it when its
  layout (scene layout 9, +0x14) is set to state 0x3F17EC, which 0x136810 does after a 1-up. A
  death with the partner up calls both; with both down the miss sequence takes the life.
- Restart: after the miss the course is made again, the player constructor hook (0x12355C) runs
  again with the same player address, and Luigi's old memory is reused by other objects (the
  camera then read garbage through him: crash at 0x2CFBB4). A repeat of the hook is now a new
  course run (COURSE_ID: scene changes and runs), so Luigi is made again and the co-op state
  (camera, deaths, note blocks, moves) starts over. Deaths count only once both players have
  been seen standing in the run.
- Test switches: MSR_COOP_SHOT also saves the bottom screen (coop_NNN_bottom.png).
- Evidence (World 1-1, test save, MSR_COOP_GOTO into the pit's DeathArea at 7400 -1500 -3575):
  Mario down at 82.04 s, camera on Luigi, no "Too Bad", Mario back beside Luigi at 92.07 s; Luigi
  down then Mario down: miss, course made again at 87.75 s with both, Luigi down again at 95.04 s
  and back at 105.07 s; both hit by the Goomba near 50 -900 -6600 (state 0x3CFBC4): miss and
  restart. Bottom screen: x4, x3 (one down), x2 (the other down); x4, x3, x2 with a miss after.
- Revived as Super Mario (user: a player revived after an enemy death came back dying again).
  Seen: revived at 94.67 s, back in state 0x3CFBC4 at 94.71 s, a second life lost. A debug watch
  on the state machine's next state found the transition list 0x18144C: its condition 0x2D2ACC
  asks 0x32B6E8, the byte +0x10 of an object of vtable 0x3CD9A8 at the player data block
  ([actor+0x74]) +0x1B4, which 0x182358 sets when a hit finds the form 1 (small); nothing clears
  it. The form is the block's +0x194 (0 big, 1 small), with +0x198, in the object of vtable
  0x3D0940 at +0x188 (a watch and dumps: 0 at the start, 1 after the death). The model holder
  (vtable 0x3CD9BC, Mario +0x538, Luigi +0x524) shows it; its slot 0, 0x182704, changes over to
  the form r1 points at. The revival now sets both form words to 0, clears the byte, and calls
  0x182704 if the model is not the big one. Evidence: Goomba death at 84.61 s, back at 94.67 s,
  fall, land, stand, big on the top screen at 97 s and 103 s, no second death; the pit revival
  unchanged (back at 92.07 s, standing at 93.40 s).
- Not yet tested: lava and crush deaths (the query should cover them), game over at 0 lives,
  Luigi as player one, a hit on a revived player (he should only shrink).

## 2026-12-10 (evening): Windows co-op: player two is the other brother; death research

- Asked (user): player two should be Mario when Luigi is player one (picked on the world map);
  shared lives, with a dead player brought back beside the living one after 10 s and the usual
  "Too Bad" only when both are down, and the camera on the living player.
- Found: the course player's config comes from "the player is Luigi" (0x277CE4: [holder]+0x3A
  clear and 0x326E48): 0x2605F8 picks the model table (Luigi 0x3B9534, Mario 0x3B94C4) and
  0x260618 the voice object (Luigi 0x42F2C0, Mario 0x3F1C80, both made by the static
  constructor at 0x38698C). The animation table (config word 1) is shared.
- Changed: player two gets the other brother's model table and voice, by player one's config
  word 0. Receipt lines name the players by character. Not run with Luigi as player one: the
  test save has not unlocked him, and forcing the choice (at 0x277CE4, or only at the two config
  choices) crashed at boot, on the world map, or while the course loaded (read of 0000008C),
  as the game had not prepared Luigi's files.
- Found (death, World 1-1 death area at 7400,-1550,-3575; trace-only logs added for positive
  DeathArea checks (0x26D28C), placements (0x2698A4) and each player's state, the nerve read
  as 0x173F34 reads it through the player's +0x98 interface):
  - Both players' death-area check succeeds (0x18144C, from the per-player sensor update
    0x309008), but only player one dies: the scene polls player one's state (the +0x98
    interface, slots 0x00, 0x0C and 0x30; 0x212B24 and the miss sequence at 0x12295C) and
    plays "Too Bad" itself. A player two dropped there falls forever.
  - Player one's own state does not change for the death (it stays in the state it fell in,
    vtable 0x3CD8C8) until the course restarts (vtable 0x3CC450 at 86.68 s); the restart does
    not go through the placement call 0x2698A4.
  - At that restart player two's state becomes null, and player two is gone from the course
    (msr_coop_create is not called again: same player one, same scene).
- Not done: shared lives, the 10 s revival, the "Too Bad" only for both, player two's deaths
  (pits, enemies, lava), and player two after a restart.

## 2026-12-10 (later): Windows co-op: the camera follows the player in the lead

- Asked (user): build the camera that follows the player furthest along.
- Found (a census of the player-one getter's callers at its return, 0x189168, and swapping them
  one group at a time, judged from top-screen PNGs with Luigi placed at the far pipe): three
  reads drive the course camera. 0x2CFBB4 is the camera's target update (player one's position
  through 0x27A5C4, then the player directly three times). 0x180A08 looks up the "CameraArea" at
  that position, and 0x159CB4 the "CameraWaveArea". With only the area lookups swapped, the
  camera took the pipe's top-down shot but still aimed at Mario. With only 0x2CFBB4 swapped, it
  aimed at Luigi from the wrong area. With both, it was framed on Luigi as with the whole
  player-one swap.
- Changed: those reads get the leader; every other system still gets Mario. The lead is taken
  along the camera's horizontal view direction, from its position and look-at at the course
  camera step (0x140408), with a 400-unit margin before it changes hands, and it is held during
  pipe rides. A player more than 1500 units from the leader, or 1200 below, for 0.75 s is put
  beside the leader on the leader's last still spot (same height for 10 frames), at most once
  every 3 s. MSR_COOP_CAMERA=mario keeps the old camera.
- Checked (World 1-1, test save, scripted entry): Luigi placed at the far pipe exit at 82 s.
  "The camera follows Luigi at 82.04s", then "Mario brought beside Luigi at 818 850 -8575"; the
  86 s screen shows both at the pipe. Luigi sent back to the start at 98 s: "the camera follows
  Mario at 98.05s", then "Luigi brought beside Mario at 888 850 -8574"; the 100 s screen shows
  both. No Break or crash through 108 s.
- Not checked: a real two-player run through a whole course, Rail, Tower and side-view areas,
  and other courses.

## 2026-12-10: Windows co-op: what the course camera follows

- Asked (user): does the camera follow a linear path, and could it follow the player furthest
  along instead of always Mario?
- Found (a scratch RomFS/NARC/BYML reader over each StageMap archive's CameraParam.byml): course
  cameras are camera areas, not one path. Across all stages there are 2058 Parallel areas (a
  fixed angle and distance, following the target inside an optional limit box), 83 FixAllSpot,
  56 FixAll, 35 Rail, 30 Tower, 24 Follow, 12 ParallelTarget, 11 FixPos, 10 ParallelVersus
  (the Bowser stages only), 9 Anim, 5 FixPosSpot and 4 DemoTarget. World 1-1 (FirstStage) has
  30 Parallel areas and one FixAllSpot.
- Found: the camera follows the scene's player one (the getter 0x189158 reads
  [0x28E680()]+0x5C) and picks its area from that player's position each frame. Test: World 1-1
  with the test save, Luigi placed at the far pipe exit (818,850,-8575) at 82 s, and player one
  set to Luigi at 88 s (new test switch MSR_COOP_CAMTEST). The top screen at 85 s shows Mario at
  the start; at 95 s it shows Luigi at the pipe, framed by that area's camera.
- Not done: following the lead player for real. That needs only the camera's read of player one
  redirected (35 functions call the getter, among them trees, pipes and note blocks), a "furthest"
  rule (distance along the camera's view direction, with a margin so the camera does not
  flip-flop), and a catch-up for the player left off-screen.
- Test tooling (trace only): MSR_COOP_ENTER_W1_1 brings back the scripted World 1-1 entry; its A
  press is now 0.4 s, wider than a fast-boot frame (12 VBlanks), so it is no longer missed by
  timing. MSR_COOP_SHOT and MSR_COOP_SHOT_DIR save the top screen as PNGs.

## 2026-12-09 (late night): Windows co-op: 100% save crash; start on the world map

- Seen (user): Play-W1-1-2P.cmd stopped right after boot once it used their solo save (100%
  completion, Luigi unlocked); solo play with the same save ran fine.
- Found: the receipt showed "the game called Break" just after Luigi's creation. A new receipt line
  at the frame-heap allocator's failure path (0x2F32C0) read "heap 168D4BB4 full: 14720 bytes
  wanted, 6448 free (size 7340032)". Logging large frame-heap creations traced that heap to
  0x24F33C, which makes "SceneHeapResource" from a per-scene setting (8 MB by default). The world
  map this save opens on asks for 7 MB, which leaves no room for Luigi's second set of models.
  The test save boots into a scene with the 8 MB default, which is why the earlier tests passed.
- Changed: with co-op on, 0x24F438 adds 2 MB to the scene resource heap. Break now also writes
  the stack's return addresses to the receipt.
- Changed (user request): co-op no longer presses through the menus into World 1-1. It boots
  normally, with no fast-forward and no "Loading World 1-1" screen, and Luigi joins on the world
  map and in each course. MSR_COOP_HOLD now takes several `;`-separated items and works in menus.
- Checked: a copy of the user's save with scripted A presses reached the world map. Luigi was
  created beside Mario (9.3 s), with no heap-full line and no Break, through the 30 s limit.

## 2026-12-09 (night): Windows: steady 30 fps; co-op note blocks and pipes

- Seen (user): the Windows build ran slowly in the W1-1 co-op test; a receipt of theirs showed 0.82 to
  0.96 s of guest time per second in the course.
- Found (MSR_UNPACED=1, new: no VBlank pacing): the same course runs 1.4 to 2.0 times real time, so
  the game was not short of speed. Pacing receipt lines (new) showed the cause: the game does a 30 fps
  frame's work inside one VBlank period (about 40 ms when paced), so every other VBlank came more than
  a period late and win_frontend.c's pace_vblank reset its clock, dropping up to 2.9 s per 5 s; and
  Sleep woke up to 16 ms late. Optimizing the code (-O2, no trace ring) changed nothing measurable.
- Fix (win_frontend.c): late VBlanks are made up instead of dropped (the clock lets go only after 8
  periods behind, a load); waits on a high-resolution waitable timer and spin the last millisecond;
  the window paints from its own copy of the screens, not under lcd_lock. Title bar: the game's
  pictures per second. build_windows.py: -O2 game code by default, --debug for the old flags.
- Checked (W1-1 co-op, Vulkan, Arc B580): 1.00x in every 5 s line of the course (0.98 to 1.02),
  "pacing: ... 0 hitches" in every line after the load; the title shows 30 fps.
- Keys: jump Space (was M), run Shift (was N).
- Note blocks: the bind helper 0x2786A4 (21 callers: trees, note blocks, pipes, ...) attached player
  one's action controller (+0x94) whoever touched the object; it now takes the sender's player for
  every caller. The note block's jump component (made at 0x14891C) keeps one bound controller at
  +0x10, and a second player bound during a bounce replaced the first, who froze. The first now stays
  there, the second goes to a slot in coop_test.c, and the bounce state's five calls on the slot
  (0x1487B8, 0x14881C, 0x148884, 0x148898, 0x1488B4) are repeated for it. Checked (both players
  placed on the note block at 1250,450,-8450): both bounce together for 20 s; before, Luigi stayed at
  y 543 while Mario bounced.
- Pipes: the pipe judged the player asking to enter by player one's orientation (0x27863C called at
  0x2F571C); now by the sender's. When a pipe binds a player (0x2F5864), the other one is put down
  beside them once they have come out of the exit pipe and landed (the move goes through the action
  controller's placement call, vtable slot 2, the one note blocks use). Checked (W1-1 pipe at
  -8300,100,-2750): Mario enters, Luigi is put down beside him at the exit (818,850,-8575 by
  748,850,-8575); Luigi enters alone, Mario is put down beside him. A pipe asleep because player one
  is far away gets no messages from Luigi (shared camera: not reachable in play).
- Test switches (MSR_COOP_TRACE): MSR_COOP_GOTO and MSR_COOP_HOLD script positions and buttons.

## 2026-12-08 (end): version 1.0.1; test switches removed; the tested shaders kept

- Version 1.0.1 (main_nx.c, installer): the 12-07/08 fixes (W1-1 bushes, 60 fps shadows, Single
  screen by default) for the installer. v1.0.0 stays the private test pre-release.
- Removed the SD test switches qflip_off.txt and pos_round.txt (dk_pica.c): the flip stage always
  on, the output position never rounded, as the user played and confirmed. The vertex shaders'
  text is unchanged (base.z stays 0), so the console's shader caches (v5_) and packs stay valid.
  The probe's MSR_F24POS and MSR_QFLIP stay for comparing.
- prebuilt_shaders: pica_vsh (changed 12-07) and the new pica_gsh were compiled by uam in every
  build (uam is not byte-stable); the 1.0.1 build's are kept (mkshaders.py --save). A rebuild then
  gives the same NRO byte for byte (52ee22a2).
- Console (run628, 1-1 start, catcher route): version 1.0.1 shown, no test-switch lines, shadow
  passes blended apart 0 in every line, 4 rings kept, none with streaks. Installed on the dev console.
- Installer (Linux x64, --cli, empty work folder, source as a GitHub-style zip of c347cf2 and the
  release files next to it, HD pack): 6 min 3 s; mkshaders compiled nothing (the prebuilt shaders
  used); its NRO is not byte-equal to build_nro.sh's (it carries the template's shader pack: a larger
  ro segment, the code laid out after it), so it was run on the console (run629): version 1.0.1,
  1,322 shaders from the pack, 0 draws waited for a compile, passes blended apart 0, no catches, 60
  fps with HD textures. (The Linux tarball unpacks to a folder: the release files go next to the
  program inside it.)
- Released: tag v1.0.1 = c347cf2, pre-release "SM3DL-nx 1.0.1 (test)" (repository still private),
  the same three files as 1.0.0; the workflow attached all five installers. 1.0.0's macOS job had been
  cancelled before it started (no runner given in 15 min); this time it ran.

## 2026-12-08 (late night): black streaks for one picture: one block's shadow pass followed another block

- Seen (user, run621 videos/bursts, then run623 with the flash catcher, build 88de1b8a): black
  vertical streaks for a moment, many places, first by W1-1's blue block and ? blocks. The catcher
  kept 8 rings; the draw log was on.
- Found (draw log, run623 pictures 598, 2273, 2493 = the caught ones): W1-1's row of blocks has
  60-vertex shadows that differ only in c25, their place (-150, -50, 50, 550, 1650; 7025 to 8125).
  The 12-08 night rule took "at most one register apart" for a shadow's two passes, so it took
  neighbouring blocks for twins. When the game drew one more block in the second run, a pass
  followed another block's partner: block 1750 drawn at 800 (paired with -150), 8125 at 7775. Its
  two passes then stood in two places: streaks of stencil. All true twins in the logs differ only in
  c21 (a colour) or in nothing.
- Dead ends on the way: a race on vertex data (no: every replayed draw reuses the live copy,
  receipt "replay draws using the live draw's data" N of N); rows kept as B (no: my tolerance was
  too tight for values of 4,000); wrong partners by distance (no: all under 0.09).
- Fix (interp.c vol_twins): twins differ in at most one register whose values all lie from 0 to 1
  (a colour). Test counter (receipt): "two passes of one blended apart", true twins found on their
  own, 0 expected.
- Checked (same catcher route at the 1-1 start, back to back): old rule (test build, run625):
  counter 2 to 17 per 5 s, 2 rings with streaks (pictures kept); fix (run626, a3cda230): counter 0
  in all 29 lines, 4 rings kept, none with streaks (motion near the threshold). Pairing counts as
  before. Installed on the dev console.
- Confirmed (user, same night, a3cda230): W1-1 and W6-4 played, no graphical issues: no streaks,
  shadow blinks or shake.

## 2026-12-08 (night): shadows shook in camera changes after the evening fix; shadows paired by object

- Seen (user, run611 and videos, build aff78b24): better, but shadows under objects shook at some
  angles and in camera changes. Receipt: up to 3,700 shadow passes per 5 s left as in B (about 25 a
  picture); a pass left as in B is half a frame behind every other picture: a shake.
- Found with receipt lines for each pass left as in B (test builds, run613, run615, run617, run619):
  1. The camera-register rule failed for W1-1's 78-vertex shadows: their place is in c3 to c5 too
     (the model-view rows); with those left out all of a kind looked alike and none was sure.
  2. Those 78-vertex shadows change signature every frame (their boxes are made anew in another
     buffer): no draw of A had their signature. Before 12-08 a later pass (by place) paired them; the
     shadow pass dropped that pairing and found none.
  3. Mario's two passes are identical (not even c21 differs): both named the same partner, only one
     could be paired, and the two-pass rule then left both as in B.
  4. Mutual-nearest alone left near-identical shadows (0.1 to 0.5% apart) unpaired at random.
- Fix (interp.c match_sets, replacing the earlier shadow passes and the two-pass rule): shadows are
  paired by object. A shadow's kind is program and vertex count (not the signature). Each set's two
  passes of one object are found (same kind, at most one register apart); only first passes are
  paired, from the whole of A: mutual nearest within FAR; else the nearest free within VOL_NEAR
  (0.02); else, when A and B have as many of the kind, the nearest free within FAR. The second pass
  takes that object's second pass. Otherwise both stay as in B. interp_off 2048 turns it off.
- Checked (run620, red/blue block area, camera swings, 4 bursts): 3,000 to 11,600 passes per 5 s
  paired, 0 to 105 left as in B (one moment 578: objects coming into view); what is left was shown
  (run619) to be objects with no partner of their kind in A, or new ones beyond A's count. 96 burst
  pictures clean; matching 1.3 to 1.8 ms a frame. Installed on the dev console (88de1b8a).
- Not shown: W6-4 (user to look); whether the shake is gone to the eye (user).

## 2026-12-08 (evening): shadows paired with the wrong object (trees, ? blocks): shadow passes paired strictly

- Seen (user, run607 and two videos, build 7b06dfda): most blinking gone; still some under ? blocks
  and trees in W1-1, and under ? blocks in W6-4 (block textures there fine). Burst 1 of run607,
  picture 3: the right-hand tree's round shadow missing, two round shadows on open grass.
- Cause: a shadow pass paired with another object of its kind. The two passes now agreed (no box),
  but both stood halfway between two trees. Shadows come as two long runs of draws, so a pass's own
  partner can lie beyond WINDOW (48) when objects come or go, and the nearest within it is another
  tree; it was within FAR (run604: own partner at most 0.013, another object's 0.07).
- First try (deba6f8c, run608): whole of A, VOL_FAR 0.05 and three times as near as any other
  object. Far too strict: 1,000 to 4,000 passes per 5 s left as in B, because in a camera turn every
  pass is far from its own partner too. Not kept.
- Fix (aff78b24, interp.c match_sets): a still object's pass differs from its own partner only in the
  registers the camera changed (W1-1: c3 to c5), from another object also in its own place (c25,
  c26). The camera's set is the most common set of differing registers between each pass and its
  nearest candidate; a candidate in the whole of A differing only within it is the pass's own.
  Others (moving objects) by distance: VOL_FAR and three times as near, or FAR when it is the only
  object of its kind (Mario's shadow). Otherwise the pass stays as in B. Then the two-pass rule.
- Checked (run609, run610, tree route at the W1-1 start with the camera turning): 2,000 to 7,000
  passes per 5 s paired by the camera's registers, 0 to 320 left as in B; 96 burst pictures clean,
  one burst with a ? block and its shadow through a camera turn. Matching 1.3 ms a frame as before,
  late pictures as before. Installed on the dev console. W6-4 not checked by me (user to look).
- The user's save had changed (they played): the backup restore uses was updated to it first
  (old copy kept); play.sh refused to start until then, as it should.

## 2026-12-08 (day): the shadow blinks caught and fixed: a shadow's two passes paired apart in in-between pictures

- Seen: the user saw shadows blink (W1-1, the ? block by the red and blue blocks, past the water
  right of the blue block, most while the camera pivots). Six 30 fps videos of scripted runs
  (today's build 2366ede6 and 0.8.6) showed nothing, to me or to the user: a recording keeps every
  other picture, so faults in in-between pictures mostly drop out.
- Caught: bursts (burst.txt "-1 24 1 0 120", right-stick clicks while crossing the water). Run604,
  first burst, picture 19: a tall dark band rising from the ground left of the crate, a thin dark
  line through the crate and sign, the right side darker; not in pictures 18 or 20.
- Found (draw log of the same burst, interp_draws.txt): in-between picture 2030 logged 145 draws
  against about 177. Between its two frames an object came into view and the draw list shifted.
  Shadows are drawn as stencil volumes: every object's box once counting up, then all objects again
  in the same order counting down (W1-1: draws 64 to 78, then 79 to 93); the two passes of one
  object have the same uniforms but for c21, a colour not drawn. They were paired on their own:
  B72, a new object's first pass, took A72 (another object, 312 units away, distance under FAR),
  while its second pass stayed as in B. The two boxes stood apart, the count was left over, and the
  box showed as a dark shape. interp.c is unchanged since before 0.8.6, so this is older than the
  W6-4 work; why it was seen only now is not known.
- Fixed (interp.c match_sets, end): draws that write the stencil (Snap.vol: 0x105 bit 0 and ops in
  0x106) are grouped with their other pass (same signature, at most one used register apart); when
  the two were paired differently, both take the nearer pairing, or both stay as in B when either
  has none. interp_off 2048 turns it off (burst.txt fourth number). Receipt: "shadows whose two
  passes were paired apart, made alike".
- Checked: build 7b06dfda, two runs of the crossing with four bursts each (run605, run606): the
  rule fired 3 and 4 times a run (2 passes each), and all 96 burst pictures are clean. Installed on
  the dev console as sm3dl.nro. The user's eyes are the final check.
- Not shown: that nothing else blinks; pos_round.txt (output rounding for stencil draws) and the
  quaternion-flip stage were not the cause found and stay as test switches for now.

## 2026-12-08 (night): shadows blink after the bush fix (open); pos_round.txt to compare

- The user, with the bush fix (2e727ea5): "a lot of flickering" of shadows (coin blocks, other objects) from
  the red and blue blocks of W1-1 to the end of the stretch; two more videos and run577's two bursts.
- What the recordings show (30 fps captures of the 60 fps output): one or two real one-picture shadow blinks
  per 30 s (two dark rectangles by the crate for one picture, a strip by the yellow platform); the user's
  older recordings (installer build, rounding on, no flip stage) none. The other one-frame events are the
  whole picture off by a little (not new: 36 in an older video) and texture-edge shimmer between real and
  in-between pictures (same count in every build: runs 571-573, fence bursts). Bursts (run577) caught no
  blink. Not shown which change brings the blinks: the position no longer rounded, or the quaternion flip
  stage (geometry shader for lit draws, shadow volumes included).
- The shadows (probe, fence capture, MSR_STSEQ): each is a closed mesh drawn twice with depth test GREATER
  (behind the scene), the same points, opposite winding, cull 1: INCR (ops 0300), then DECR (0400); then a
  full-screen pass darkens where the stencil is not 0 (FF00FF31) and one clears it (0222). Partners' points
  identical; no fragment within 2 of 16.7 million depth steps of the stored depth (MSR_STSEQ, volume lines);
  no vertex at the far plane. Nothing fragile in the probe: the blinks are the Switch's alone.
- Console, scripted (walk.sh: routes from the W1-1 start; a held CAPTURE saves the last 30 s, fetched from the
  emuMMC album): the stream by the brick and ? blocks, and the route past the red and blue blocks to the crate,
  each with the bush-fix build, it with qflip_off.txt, and the build before (rounding on): no blinks in any
  (largest one-picture events 100 to 140 pixels against 150 to 250 for the user's). A Goomba at the crate ends
  longer stays there (one run ended on the death screen with the game suspended on HOME: play.sh end now checks
  the close).
- Test switch for the user: pos_round.txt on the SD: 1 rounds every draw's position (0.8.9: bushes break), 2 only
  the stencil draws (the shadow volumes: the candidate fix; probe: the fence picture equals rounding off but one
  pixel at Mario's shadow). Vertex shaders: base.z asks for the rounding per draw (vsgen.c, pica2glsl.py,
  pica_vsh.glsl; cache name v5_, the pack's 8 rebuilt); the probe: MSR_F24POS=2. Build 2366ede6 on the dev
  console; fence spot fine with 2 and without (runs 590, 591).
- Next: the user plays the stretch with pos_round.txt 2, then with qflip_off.txt; whichever stops the blinks.

## 2026-12-07 (late): dark patches on W1-1's background bushes (fixed: the 24-bit output position dropped); Single screen by default

- Cause (probe, capture at the fence just up from the W1-1 start, where the user sees it at once): each bush is
  drawn twice from a 630-triangle mesh, the solid pass (vertex shader entry 0185, depth written) and a lighter
  see-through pass over it (entry 0000, another vertex buffer, depth test LESS, not written), only 0.0000056
  nearer at w ~59500. 0.8.9 rounded every vertex shader's output position to 24-bit floats (the PICA's output
  registers); that error is as large as the gap, so the second pass fell behind the first on whole triangles
  and the darker solid pass showed through: hard-edged patches. Probe: the second pass's depth failures 1128
  rounded, 632 not; the second bush's dark polygon there with the rounding, gone without.
- Fix: the output position is no longer rounded (pica_vsh.glsl, vsgen.c, pica2glsl.py; the reference
  renderer the same, MSR_F24POS=1 to compare). The inputs stay rounded: that was what fixed W6-4's block; the
  probe replays of both W6-4 captures equal the earlier rounding-off check (block clean). The console's
  cache names vertex shaders v4_<key> now, so v3_ ones made with the rounding are not loaded; the dev pack's 8
  vertex shaders rebuilt (the installer's pack holds only fragment shaders).
- Console run567 at the fence, 3x, the user's settings: the dark band on the left bush gone in every burst
  picture (run558 the same spot before); the user, watching: "it might be fixed".
- Ruled out on the way (console runs 538-566, the user's tests): the shadow darkening (dbg.txt 2),
  resolution (1x shows it), widescreen, 30 fps, HD textures off, the general fragment shader (8192). The
  general vertex shader (4096) cannot draw this scene (blue screen at about 1 fps): not tested.
- Also: dbg_live.txt (test only) makes the game read dbg.txt again every 2 s.

The first look, before the cause:


- User report (1.0.0 from the installer, main Switch, 4 videos; "the dev switch has the same issue"): darker
  patches on the round background bushes of W1-1, at the level start, by the fence after the stream and
  largest in the binoculars near the goal. Zoomed: hard-edged, evenly darker parallelograms that change from
  picture to picture, while the camera moves. Also seen in video 4 at 30 fps (after a resolution change), so
  not only in-between pictures.
- Not shown yet: the cause. Ruled out or weakened so far:
  - Fragment lighting's quaternion sign: the PICA (and Citra) negate a triangle's corners whose quaternion
    points away from the first's before interpolating; we did not. Added (pica_gsh.glsl, a geometry stage
    for lit draws; sw_raster.c; qflip_off.txt and MSR_QFLIP=0 turn it off). Probe, W1-1 start, 41 frames:
    off against on, at most 5 pixels a frame differ. The bushes do not need it there, and a quaternion
    fault would make a gradient from a corner, not an even, hard-edged patch. Kept (it is what the hardware does).
  - The 24-bit output position (0.8.9): probe replay at a bush pixel identical with MSR_F24POS 0 and 1.
- Probe (capture at the W1-1 start, MSR_PIXWATCH): the bushes are part of one lit draw (the distant landscape,
  479 triangles). A stencil shadow volume passes behind them (faces at depth 0.931 and 0.933 against the
  bush's 0.885, depth test GREATER, +1 and -1: no shadow). The patches' shape fits such a volume whose two
  faces stop cancelling on the Switch; not shown.
- Console (runs 538-550): no scripted run reproduced the patches (start view, camera turned, walking, 4
  bursts; the opening pan). burst.txt takes a fifth number now, the first row (0 to 240), so a burst can
  hold the top of the picture. (A right-stick click in single screen brings up the pointer: the later bursts
  of run 550 show its panel.)
- Single screen is the default layout for a new settings file (port_menu.c); existing settings files keep theirs.

## 2026-12-07 (night): HenrikoMagnifico's HD pack in the installer

- User: permission from HenrikoMagnifico to use the HD textures; add them to the installer, with credit.
- The release carries sm3dl_textures.pak (Super Mario 3D Land 4K 1.2.0b, 1080p, converted by texpack.py with
  Pillow 13.0.0 / numpy 2.5.5; 75,593,976 bytes, SHA-256 42186fb1...) in tools/release_files.json (optional).
  make_sd.py --hd-textures [file] downloads it (streamed to .part, checked) or takes a copy; no numpy or Pillow
  needed. A run without textures now removes a pak left in the output by an earlier run.
- Installer: HD textures as three choices, HenrikoMagnifico's pack (default; credit line and a link to the
  author's page), a downloaded Citra/Azahar pack, none; pak next to the installer used offline.
  Error shown on a crash: the last output line (a syntax error of mine showed only "see the details").
- Credit: README (HD textures section, Credits), NOTICE.md (with the installer's Python and Avalonia).
- Tests (Linux --cli): with the pak next to the installer, only capstone installed, pak on the card identical
  to the release's; then "none": the pak gone from the output; make_sd download while private: clear 404 message.
- The port turns HD textures on whenever a pak is there (port_menu.c: g_set.hd = 1 by default).
- Workflow: by hand with a release tag, it builds and attaches the installers to that release.

## 2026-12-07 (evening): the installer; devkitPro's packages pinned like SwitchWakerHD

- Toolchain (user: "do number one the same way as switch waker hd"): tools/toolchain/lock.json pins the devkitPro
  packages the build needs (gcc 15.2.0-7, binutils 2.45.1-2, libnx 4.12.0-1, deko3d 0.5.0-1, switch-tools 1.13.1-1,
  uam 1.1.0-1 and the portlibs) with their SHA-256 per system; tools/toolchain/fetch.py downloads them from
  pkg.devkitpro.org with pacman's User-Agent (the server refuses others, as SwitchWakerHD found), checks them and
  unpacks them into the work folder (13 packages, 118 MB, 16 s). make_sd.py --toolchain pinned is the default.
  Two fixes on the way: hard links in the packages (aarch64-none-elf-g++) were copied without their mode (now
  copy2), and libnx's switch.specs reads DEVKITPRO (nxbuild.py now sets it for every tool it runs).
- Pinned build from an empty folder with only the dump: sm3dl.nro identical to the Docker build (f8248fde...);
  with the template 0fe9be8a..., pack of 1322 shaders.
- tools/release_files.json: the release's two files that are no game data, libuam.a and shader-template.sealed,
  with their SHA-256; make_sd.py downloads them from the release of its version (or SM3DL_RELEASE) when not given,
  and checks them. Without a v1.0.0 release yet the download gives a clear message (404, use --libuam/--shaders).
  libuam.a has no local paths or other private strings (strings). --no-shaders leaves the template out.
- make_sd.py --textures takes .7z and .rar too (bsdtar, tar or 7-Zip); an archive is unpacked once and again when
  another (or a changed) archive is given (a stamp; before, a second archive would have reused the first's images).
- installer/: SM3DL-nx-Installer, .NET 8 + Avalonia, one self-contained file per system (win-x64, osx-arm64,
  osx-x64, linux-x64, linux-arm64), modelled on SwitchWakerHD's desktop installer. It downloads its own Python
  (python-build-standalone 3.14.7, SHA-256 from the release's SHA256SUMS), installs capstone, numpy and Pillow by
  hash (pip --require-hashes --only-binary :all:, isolated; installer/python_lock.py writes python_lock.json),
  downloads this release's source and runs make_sd.py, showing its steps; then copies to a chosen SD card and reads
  each file back (a second copy when one differs). Window: dump, optional HD pack (with a link to the author's
  page), work folder; progress with details; card choice. --cli for the same without the window, --screenshots
  for the pages headlessly (looked at: setup, progress, error, done). installer/build.sh (dotnet, or the SDK's
  Docker image); .github/workflows/installer.yml builds all five on a published release (macOS on a Mac runner,
  signed ad hoc: Apple Silicon runs nothing unsigned) and attaches them.
- Test, Linux x64, --cli, empty work folder, source as a GitHub-style zip, the .7z texture pack, copy to a folder:
  6 min 14 s; all six SD files identical to make_sd.py's, sm3dl.nro identical. The texture pak differed at first:
  Pillow 12.0.0 in the lock against 13.0.0 in the venv (both fine; same index); the lock now has 13.0.0 and the
  second run gives an identical pak. Second run on the same folder: 1 min 1 s, every step reused.
- The release's files next to the installer (sm3dl-nx-<version>.zip, libuam.a, shader-template.sealed) are used
  instead of downloads: offline, and for testing while the repository is private (anonymous downloads get 404).
  Tested: the Linux installer with only those three next to it, same NRO.
- Not shown: the Windows and macOS installers were built (Windows cross-built here) but not run; the window was
  only rendered headlessly, not clicked through; the installer's NRO was not run on the console (its runtime is
  run536's, its pack the same 1322 entries). The Mii data option of make_sd.py is not in the window.

## 2026-12-07 (later): the shader template; version 1.0.0

- Version 1.0.0 (user: "time to bump the game version to 1.0.0").
- Fragment configuration records hold 45 registers each, all configuration (texture units 080/083/08F, combiner
  stages C0-FC without the constant colours, alpha test 104, light configurations 149-1B9, lighting 1C2-1C6, table
  inputs, absolute flags and scales 1D0-1D2, permutation 1D9); no table data (1C8-1CF, the fog table) and no
  colours. Records found: fs_all.bin, fs_run005-007.bin, one fs_new.bin, and 17 probe replays of every capture with
  MSR_FS_DUMP: 661 configurations. They make 908 of the current pack's 930 fragment shaders; the other 22 have no
  record anywhere and no replay asked for them (probably keys from before a key change).
- tools/shaders/template.py: make / open / guard. Sealed with a key from code.bin's contents (SHA-256 counter-mode
  stream, HMAC tag; standard library). The guard refuses a record with any other register and any run of 48 bytes
  shared with code.bin or romfs.bin (32-byte windows at a 16-byte step; 5 s). Checked: the real records pass; 48
  bytes of code.bin or 60 bytes of romfs.bin at an odd offset are found; a register 1C8 is refused; a different
  code.bin does not open it. shader-template.sealed: 661 configurations, 251,228 bytes.
- Vertex shaders stay out: their records are the game's own programs (6 of 8 are not stored plainly in
  code.bin or romfs.bin, so no recipe without unpacking archives). The console compiles them (below).
- tools/shaders/build_pack.py: records -> fsgen.py -> uam (parallel) -> mkpack.py: 1322 fragment shaders in 25 s
  (7 jobs). make_sd.py --shaders <template>: step 3 of 6, in Docker or natively; the pack goes into the NRO.
- Clean copy, Docker, with the template: NRO 1.0.0 (nro_info: name, Thorhax, 1.0.0). Console run536 (W6-4 on the
  test save): pack 1322 shaders, every fragment draw specialized, none waited for a compile; the 8 vertex shaders
  compiled on the console in 0.24 to 4.7 s (in the background, interpreter meanwhile; once, kept in shadercache4).
  60 frames a second. Save, settings and burst restored.

## 2026-12-07: one command from a dump to the SD card (make_sd.py)

- Goal (user): a public release players can install from their own dump, modelled on SwitchWakerHD (no NRO
  published: the player's computer translates and builds; shader states as a sealed template; installer apps).
  Step 1 of 3, the script; the shader template and the installer apps come next.
- tools/switch/nxbuild.py: nxgen.sh, mkshaders.py and nxbuild.sh as one Python build with the paths as arguments,
  run by tools/switch/build_nro.sh in the Docker image and by make_sd.py natively (DEVKITPRO) or in Docker. Paths
  in the objects are mapped to the container's (-ffile-prefix-map), so both give the same NRO.
- uam is not deterministic: vram_store and vram_transfer_img came out in 6 and 6 variants in 12 runs each (the
  same with address randomisation off: one variant per memory layout). The renderer's own 19 shaders are now
  kept in tools/switch/prebuilt_shaders/ (from the tested 0.8.9 build, with the SHA-256 of their GLSL; an
  exception in .gitignore); a shader whose GLSL changed is compiled again (mkshaders.py --save keeps a new set).
- tools/make_sd.py --dump <.3ds> --libuam <libuam.a> [--toolchain docker|devkitpro] [--textures <pack>]
  [--mii <file>]: extract (checked), translate (capstone 5.0.3), build, extras, lay out <work>/sd/switch/sm3dl/;
  each step is skipped when its result is up to date.
- Checked: the new build of 0.8.9 (Docker, from scratch) = the tested NRO byte for byte; build_nro.sh through it,
  the same. A clean copy of the repository with a fresh Python (capstone only), the dump and a native devkitPro
  (copied out of the same image): 4 min 20 s, NRO = the Docker build without pack and with the standard icon
  (eb4df89a...). A rerun skips extract and translation (39 s). --textures with the HenrikoMagnifico pack folder:
  same index as the personal zip's .pak, 10 of 282 images a few bytes apart (numpy 2.5.5 here).
- Not done: devkitPro's package server answers this PC with Cloudflare's 403, so no pinned toolchain download yet
  (left alone); libuam.a must come with the release (built by tools/switch/uam/build.sh); Windows and macOS not
  tried. HD textures: the pack's author offers it free (henrikomagnifico.com, "free and non-commercial"); the
  README links there, not re-hosted.

## 2026-12-06: the shimmering block in W6-4 (0.8.9)

- Tester report (0.8.5) and the user's own runs: of the four wooden blocks Mario stands on in W6-4, the right one
  shimmers (fine streaks across its top) while he moves; every other block is fine.
- Ruled out by the user's console tests (runs 530, 531, videos): the in-between pictures (the same at 30 frames a
  second) and texture filtering (0.8.7 gave game-mipped textures trilinear filtering with anisotropy under Smooth
  textures: no change either way; reverted).
- Probe replay of the user's capture (MSR_PIXWATCH, now logging each fragment's outcome; MSR_PIXALL every vertex): no
  shadow pass on that block; one draw (90 vertices) holds two quads on its top, with different texture coordinates,
  at almost the same depth (24-bit depth EB1D6A for both), depth test LESS: the winner changed pixel by pixel.
- 0.8.8 rounded the vertex shaders' output position to 24-bit floats (the PICA's output registers): the user saw the
  streaks turn into large patches of the other quad ("different, not better"; the probe showed the same).
- Cause (probe MSR_VSIN_DRAW, the vertex shader's inputs): the two quads' positions are the same but for one corner,
  z 2994.00903 against 2994.01001. The PICA loads float attributes as 24-bit floats (16-bit mantissa, a step of 0.046
  there): both become the same value, every result after that is the same, and the first quad always wins.
- Fix (0.8.9): float attributes rounded to 24-bit floats on load (fetch_attr in pica_vsh.glsl, pica2glsl.py and
  vsgen.c), the output position too; the reference renderer (pica_shader.c) the same, on by default (MSR_F24IN=0,
  MSR_F24POS=0 to compare). Probe replays of both captures (runs 530, 533): the block's top clean, about 600
  pixels of the picture changed. The shader pack's 8 vertex shaders rebuilt (same registers, no scratch); the
  console's cache names vertex shaders v3_<key> so those made before (vs_, v2_) are not loaded.
- Console: run534 (0.8.9, W6-4, 60 frames a second, every draw on a translated vertex shader); the user at the spot:
  "finally fixed".

## 2026-12-03: the bars in the Luigi photo (0.8.6)

- Tester report (0.8.5): the jail picture of Luigi (story and Toad House album) drawn with 3 bars at twice
  the spacing, or white/olive stripes; the real 3DS has 6 even bars. The bars are pane PicPrison of
  LayoutData/PhotoLuigi, texture MyPhotoL_08.bclim: a 512x8 ETC1A4 strip, decoded on the CPU (not in VRAM).
  The ROM data and our ETC1A4 decoder give 6 right bars (PC harness); the probe's pictures are right.
- Console run524 (0.8.5 + a test switch that pictures the GPU's copy of the strip): the strip was decoded
  and uploaded once and never changed; the GPU's copy itself was wrong from the start (3 bars, green between,
  that day's green stripes on screen). So the upload, not the decoder or a later overwrite.
- Console self-test (mip_test.txt, dk_pica.c dkr_mip_selftest: textures of 18 shapes uploaded the way the
  renderer does, level 0 read back), run525: every texture 8 texels high (64x8 to 1024x8) wrong in all but
  the first 16 texels (64 bytes) of each row, with or without mip levels; 512x16, 8x512 and 12 other shapes
  right. dkCmdBufCopyBufferToImage into an image 8 rows high spreads its 64-byte columns at twice the spacing.
- Fix: tex_upload() sends textures under 16 high through a scratch image 16 high (g_ld_mem, K_LOAD's) and
  the K_IMGCOPY kernel into the texture. Console run526: all 54 self-test cases right (8x8 to 1024x8
  included); the album's Luigi page with even bars on a dark blue wall (runs/album4/14later.jpg). run527
  (final build, test switches removed): 54 of 54 again. Save/settings/burst restored and compared after each.
- Not looked at: other 8-high textures in the game (any CPU-decoded one was affected the same way).

## 2026-11-30 (3): the corner HUD in Mystery Boxes and Toad Houses (0.8.5)

- User report (0.8.4): the corner HUD missing in Mystery Boxes and Toad Houses outside World 1 with the game's own
  textures; fine with HD textures on. Our run514 (0.8.3, HD off, box empty) shows it too in W4's box (missed then).
- Cause (probe pictures of World 1's box): there the item box's arrow buttons are dimmed (pale yellow 255,255,156,
  olive arrows 222,205,98), no item can be swapped, so rule 3 failed; with the box empty no rule held past World 1
  (World 1's green bar rule 1 covered its own box). That the HD pack's buttons pass rule 3 is not shown.
- Fix: the same rule with the dimmed colours. On 446 probe bottom pictures: the 24 of World 1's box, none else.
- Console 0.8.5, test_tools/boxhud.sh (100% save, item cheat off, box empty, W4's box): run520 HD off and run521
  HD on: the W4 bar and the NO ITEM box drawn on the top screen; clean quit, save/settings/burst restored and
  compared. Not shown: a Toad House (no picture of one; its buttons are taken to be dimmed the same way).

## 2026-11-30 (2): the Mystery Box text gaps were widescreen (0.8.4)

- Console A/B of the same Mystery Box line (the user's own save copy, test_tools/boxtext.sh), 0.8.3: HD textures
  on, widescreen on (run517): gaps as with HD off, so not the HD pack (the tester's "HD on fixes it" did not
  hold). HD off, widescreen off, 60 fps still on (run518): no gaps. 60 fps off was not needed.
- Cause: pica_draw_wide_class() class 4, "corner HUD pieces of both sides in one draw", drawn once per side
  from its own edge. A line of text is a draw per font sheet, and this line's "D" and "?" are alone in one
  draw, at the two ends of a wide box: both sides, nothing across the middle, so class 4 moved them out to the
  wider picture's edges while the rest of the line stayed fitted around the centre. The receipts show it:
  0.8.3's "corner HUD" draws were 0 in the course and 600 per 5 s report (one per picture) while the line was up.
- Fix: such a draw is class 4 only if neither side touches a group placed with the middle (this frame's groups
  so far, or the last frame's, with the same touch rule as the rest); else it stays with the middle (class 0).
  A receipt line says when that happens.
- Console run519 (0.8.4, HD off, widescreen on): "Did you get the [medal] Star Medal?" without gaps in all
  pictures; the new receipt line once; corner HUD draws 2 (as 0.8.3's runs before the line); the course HUD
  (coins, item box at the edges) as in 0.8.3; per-draw widescreen time the same (15.8 vs 15.9 us mean). Clean
  quit; save, settings and burst.txt restored and compared.
- Not shown: other two-sided draws in places these runs did not reach (none were counted in the course).
- Console build 0.8.4 (untagged) installed; ELF kept as build/nx/sm3dl-0.8.4.elf.

## 2026-11-30: the corner HUD with the item box empty

- A tester's report (0.8.2, single screen): the corner HUD missing outside World 1 with HD textures off (a clip
  with no corner HUD), and with them on from after World 3's Boom Boom (4-1 too); turning HD textures back on
  seemed to bring it back. Also a Mystery Box text box with gaps ("D id you get the Star Medal ?") with HD off.
- Cause of the first: bottom_kind() took the course HUD by World 1's green bar or by the item box's yellow ring.
  With the box empty the ring is grey ("NO ITEM"), so past World 1 neither held. Our rounds (run509) had the item
  cheat on (cheat_item=4), so the box was never empty. Not the HD textures: the probe (no pack) shows the same.
- The probe's world swap keeps World 1's bar (the slots stay World 1's), so it cannot test this. New probe input
  T<x>_<y>@t0-t1 touches anywhere on the bottom screen; with it the 100% save reaches World 4's map tab and S4-1.
- Rule 3: the item box's two arrow buttons (yellow up to green 246, dark red arrows) on the light sheet under a
  bar of one colour that is not light. On 261 probe bottom pictures: all 32 the old rules took, the 34 of S4-1
  with the box empty they missed, none of the 195 others (title, files, maps, loading).
- Console run513 (new build, test profile, 100% save, item cheat off, HD on): S8-1 (yellow bar) with the box
  empty, the corner HUD with "NO ITEM" drawn in all eight course screenshots; clean quit, save/settings/burst
  restored and compared. Run514 (HD textures off, item cheat off): S8, the S7 pipe to W7, L to W4; 4-1 with the
  stored item used: the corner HUD with "NO ITEM" in every course screenshot; clean quit, all restored.
- Open: the Mystery Box text gaps (MysteryBox_Introduce in SystemMessage). The game shows it only at a file's first
  Mystery Box (the 100% save has seen it: run514 went straight to the challenge). With the user's own save from
  before the 100% save (W1-3, World 1's box not visited): reproduced on the console, 0.8.3, HD off (run516):
  "D  id you get the [medal] Star Medal  ?" in every picture once the box's 10 s run out. The probe draws the same
  line without gaps (runs/own_box), so it is the Switch build (renderer, widescreen, in-between pictures ...),
  not the game or the font. The box's other lines with colour and an icon ("Clear the room ... before time runs
  out ... a [coin]!") have no gaps on the console. Not yet tried: HD on, widescreen off, 60 fps off.
- Console build 0.8.3 (untagged) installed on the dev console; the 0.8.2 NRO and ELF kept in build/nx/.

## 2026-11-24 (night, 2): the Thorhax intro, the homebrew menu's name (0.8.2)

- Asked by the user: name "Super Mario 3D Land NX" and author "Thorhax" in the homebrew menu (nxbuild.sh),
  and the intro of the Shaolin Monks port (the same video and sound as in the other ports).
- The module is in runtime/switch/thorhax_intro with this port's log and hold (its README.md). The deko3d
  swapchain is made and audout opened only after it (one window, one libnx audout session); input is not
  polled meanwhile, and afterwards not before all buttons are up. Everything else loads behind it; the
  game runs to its first picture or sound (3 black pictures) and is held there by the port menu's pause,
  so its logo fade and jingle are not missed. The sound starts near the writer (stretch_start_near): the
  game had mixed up to 38240 silent samples while held, more than the ring.
- Console (two starts, to the title screen): run511 169 of 169 video frames shown, none late, decode 8.3 ms
  on average, then the logo fade at 60, clean quit; run512 (final build) skipped with A at 5.5 s, the press
  did not reach the game, clean quit. Not tried: HOME or sleep during the video.
- Test runs: intro_off.txt in the game folder leaves the intro out.
- Release 0.8.2 asked for by the user; the new build copied to the console.

## 2026-11-24 (night): the user's test of the 0.8.1 code

- User, on the console's build (the 09:42 one: 0.8.1's source with the version number of 0.8.0): "looks
  perfect", no issues in any item of the test list: Mario/Luigi click in Worlds 5 to 7; L and R on the
  map and the item box in ordinary play; boss fights; 1-3's waterfall; binoculars; a long session with
  many course starts; port menu settings. Left unconfirmed: StreetPass.
- README and the 0.8.1 notes brought up to date (text only, no new build).
- The homebrew menu showed version 0.0.1 for every build (user, from the 0.8.1 zip): nxbuild.sh had it
  fixed in the nacptool line. It now takes MSR_VERSION from main_nx.c; personal zip 0.8.1 remade (the NRO
  otherwise differs in the build ID and two bytes of the three shaders above). The v0.8.1 tag has the old line.

## 2026-11-24 (evening): release 0.8.1

- Asked by the user: GitHub, the release and the personal zip brought up to date. Version 0.8.1, notes
  in release-0.8.1.md, personal zip 0.8.1 (the user's own save, as before).
- Against the build of the automated rounds (09:42) the NRO differs in 45 bytes: the build ID twice, the
  version digit and four bytes in vram_store, vram_transfer and vram_transfer_img. uam is not
  deterministic there: six compiles of the same sources gave 4, 5 and 4 variants of these three (all
  other shaders the same each time). Not started on the console again.
- build_nro.sh run from the repository instead of the work folder fails at the link, after making
  empty build/ and gen/ folders in the repository (removed).

## 2026-11-24 (afternoon): the replay test set and shader records rebuilt

- A cleanup of old test output also deleted the replay captures (run441's two and the nine others),
  the fragment records behind shaders.pack and the probe's starting saves. None was in the repo.
- New replay set: 12 two-frame captures made with the probe alone (MSR_CAPTURE, MSR_CAPTURE_AT;
  1-1, 1-3, the maps of S7 and S8). MSR_NO_RIGHT_EYE=1 is needed while capturing: with the right eye
  drawn every picture comes twice and the two pictures compared are the same frame (0 moving pixels;
  the probe captures of 11-19 had this). The S8 map: matching 4.1 ms.
- Not covered any more: 1-3's waterfall (foam batches, the falls' texture rows), and the plants as
  captured in play on the console; a change there needs new captures from the console.
- Fragment records: every course slot of the 16 world tables run in the probe (MSR_FS_DUMP), with
  the console logs left: 653 configurations, 454 of the pack's 465 and 199 others. A trial pack: 1314
  shaders, the 916 it shares with the present one byte-equal. The present pack is unchanged.

## 2026-11-24 (day): the World map told in every world; automated rounds through all 16 worlds

- The map test of the bottom screen (Mario/Luigi click, L/R tabs) wanted the tab strip neutral at
  160,10, which is World 5's own tab while it is open, and a strongly coloured panel, which World 6
  (light blue) and World 7 (pink) are not: there the click and the tabs did nothing (run504: the
  receipt's tab lines stop at 5). Now colour-free: six of the eight tabs grey at y 10 and one tab's
  pointer (y 44) in the panel's colour, the nearest at least 50 closer than the next (a grey panel:
  21 against 97). On the sweeps' screenshots it takes all 522 maps the sweep's own classifier took
  and nothing else (869 other bottom screens).
- Automated rounds (single screen, the 100% save, screenshots checked on the top screen): W1..W8 by
  R with a course in each, the W7 start pipe to S7, L to S1, S1..S8 by R with a course in each, the
  S7 pipe back to W7, L to W1. Run509, two rounds: 32 courses, 57 tab jumps, each the tab expected
  (receipt); the item box (its ring) on the top screen in every course (the two misses are Mario
  falling into S2-1's pit, black pictures); every course 28-30 game pictures a second shown at 60,
  no warnings, the only pictures over 100 ms late the game's own frames while a course loads.
  Over 34 course starts in one session: no hang, thread slots given back.
- Plus is not taken for about 3 s while Mario drops back in after a lost life (runs 507/508, side by
  side and single screen; the menu comes on a later press). Presumably the game's own rule.
- The receipt cannot be read over FTP while the game runs (0 bytes): the tests check screenshots
  (single screen: map, pause, the question, the item box ring) and read the receipt after quitting.

## 2026-11-24 (morning): the item box past World 1, world tabs on L and R

- User on 0.8.0: camera fine; file select, Copy and Erase work; the Special 8 map does not
  stutter. A left stick click on the World map changes Mario and Luigi (as meant: the photo album
  is not on the map but in World 3's photo Toad House, where the click saves the page to the SD
  card). The item box was missing from the top screen in courses; wanted: a way to move between
  worlds on the map.
- Item box: single screen draws the course bar and the item box over the top screen only while
  the bottom screen is the course HUD, which bottom_kind() told by the bar's green. The bar takes
  each world's colour (green in World 1 only; blue, orange, grey, near-white, pink ... elsewhere:
  the sweep's 130 course screenshots had 16 colours), so past World 1 neither was shown. Now also
  the item box's yellow ring (160,58 / 160,198 / 90,128 / 230,128) on the light sheet; no other
  bottom screen of the ~1000 kept from the sweeps (maps, pause, files, album, dialogs) matches it.
  Console run501: W3-1, the blue bar and the stored Statue Leaf at the top right.
- World tabs (touch only in the game; LayoutData/CourseSelectWorld and ...WorldSP: BoxW1-8,
  40 wide at 20 + 40 k, y 20): on the World map L and R touch the tab left or right of the open
  one, whose pointer below it (y 44) has the panel's colour (sweep maps: within 20 for it, 130 or
  more for the others). The tabs reach the worlds of the row shown; the pipes lead between W and
  S ("You can now use pipes to travel to Special Worlds"). Runs 500/501 (single screen): at W1,
  L does nothing; R three times to W4, L back to W3, each "world tab N touched (tab M was open)";
  L in a course does nothing on the map's account.
- Test rig: a refused start (the console's save had changed since the restore point: the user had
  played) let the script's later steps press buttons on the HOME menu and its end step put the old
  restore point over the user's newer save. The save was put back at once from the copy taken
  just before (byte-checked), the HOME menu left as it was (one B closed a user picker the presses
  had opened). play.sh now refuses steps and the end step without a started game. The user's
  current save is the new restore point.

## 2026-11-22 (night): every course with the finished save; the Special 8 map at 60

- Course sweep (scratch sweep.sh, course.sh, plan.py, kind.py: the map walked with its steps
  checked on the bottom screen, each course entered, ~20 s of dash and jumps, three screenshots,
  back to the map by pause / To Course Selection / its question, each checked; the receipt split
  per course): every course of Worlds 1-8, World 8's extension and final castle (8-6, the last
  Bowser castle), and Special Worlds 1-8 with their castles and airships and the crown course,
  about 95 courses (Toad Houses and Mystery Boxes left out; the album house and Toad houses were
  visited by hand). Runs 486-496. Every course loads and plays, 30 game frames a second, in-between
  pictures made and shown for all but the deliberate cuts, no warnings in any receipt, nothing
  wrong in the screenshots.
- The thread-slot hang (evening entry) came out of this sweep.
- The Special 8 map: 22 pictures a second (console screenshots "22.0 FPS"), game threads 84-92%
  busy, the in-between thread's matching 3.8 s of every 5 s (about 35 ms a frame; 400 draws, a few
  hundred of them sparkle batches of one kind, each B draw measured against up to 97 A draws twice).
  Capture of the map (run497) replayed on the PC with MSR_INTERP_BENCH=N (probe only: the matching
  N times, its time and a checksum of the pairs): 13.6 ms a frame on the PC.
- Faster with the same result (interp.c): each candidate measured once, nearest and second nearest
  in the same pass, the distance kept for the "same place in the order" check (7.0 ms); which
  components of each register count in a distance worked out once per draw (Snap.ok), the sums in
  the same order (4.0 ms). Checksums and in-between pictures byte-equal before and after on the
  map capture and on W1-3's waterfall capture (0.74 > 0.61 ms there).
- Console run498: the Special 8 map at 60 pictures a second (59.9-60.1 refreshes), the matching
  about 9 ms a frame, game threads 30% busy.
- At the user's request the dev console keeps the finished save as its active save (the user's
  own save backed up on the SD as save_backups/GameData-own-before-100percent.bin and in the work
  folder's test_saves); the tests restore the finished save; the personal zip keeps the user's own.
  Personal zip 0.9.37.

## 2026-11-22 (evening): the black-screen hang after many course starts (thread slots)

- Course sweep with the finished save (scratch sweep.sh: walk the map, enter, ~20 s of dash and
  jumps, three screenshots, back to the map; the receipt split per course by a left stick click):
  World 2-1 to 2-4 at 30/60 with no faults; then on World 2's airship both screens went black and
  stayed so (game threads 5% busy, five draws a frame, silent), also in an earlier run after a
  course exit.
- Reproduced (run483, run484): left on the airship Mario dies at the first burner by himself; at
  the 11th death the restart never came. The receipt at quit now lists every game thread and what
  it waits on (sched_summary), and quit_dump.txt in the game folder (test only, "address words"
  lines) adds words of game memory. The main thread waited in its VSync loop (0x223C1C, counters
  at 0x41CFA0+0x154/0x158, the GSP interrupt dispatcher at 0x41D1B0 still counting); 20 threads
  "ended": the game starts a loader thread (0x1073B8) at every course start and restart, and the
  scheduler never gave an ended thread's slot back (32 slots). The 33rd thread could not start and
  the game waited for it forever. Every ended thread's host thread (8 MB stack) also stayed parked.
- Fix (os/sched.c): an ended thread hands the baton on and its host thread exits; creating a
  thread first frees the slots of exited ones (a handle of such a thread still reads as ended). A
  receipt line if no slot is free. Console run485: 42 deaths in a row on the airship (lives 95 to
  53), 60 loader threads created, no hang.
- Anyone playing long enough (about 30 course starts, restarts and exits in one session) would have
  met this.
- Build on the dev SD (byte-checked). Personal zip 0.9.36.

## 2026-11-22 (afternoon, 2): a finished save: Luigi, the photo album, the 3DS's SD card

- The user gave a finished save found online (GameData.bin, same 18444-byte format; files B and C
  at Special 8, five stars). Kept in the scratch folder only, used as the test save (play.sh
  TSAVE); the user's own save restored and checked after every run.
- Mario/Luigi: on the World map the L button sits where the layout put it (bottom screen 292,190);
  a left stick click changed Mario to Luigi and the button to M (run469 side by side, run473/475
  single screen).
- Photo album (World 3's Toad House, walked to on the map): the pages turn with the D-pad; "Save
  to SD Card" takes only a touch (A, X, Y, R do nothing). A left stick click on the album now
  touches it (album told by its beige sheet, the white page number between the dark red arrows,
  the yellow bar).
- The save went to the 3DS's SD card (archive 9: the camera's phtcache.bin, then
  DCIM/100NIN03/HNI_0001.JPG and .MPO), which the port refused (ERR_UNSUPPORTED; the receipt calls
  every refused request "save data", nothing reached the save folder). Archive 9 is now a folder
  3ds_sd next to the save folder: run472 "Saved to SD Card", a 400x240 JPEG of the album page
  (EXIF Nintendo 3DS) and the 3D MPO. Single screen (run474): the message is shown, OK and back
  work. The test photos were deleted from the console again.
- Single screen: entering a course the bottom screen is all yellow with a light corner for a few
  pictures, which the file select's rule took (run474, now logged with the colours it saw); both
  file select rules now want the white margin left of the files. A finished file's screen has its
  stars and the crown by the lives where the file-screen rule looked: two other light points
  instead. Run475-478 (both saves): file select, a file's screen, Copy, the list to copy over and
  back, all on the bottom screen in single screen; no false file select entering W3-2.
- Build on the dev SD (byte-checked). Personal zip 0.9.35.

## 2026-11-22 (afternoon): every touch-only screen that can be reached

- The game's own text (SystemMessage) names what takes a touch: the Mario/Luigi icon ("Tap ... on
  the Touch Screen"), the world tabs ("to go back to worlds you've visited"), the stored item and
  the P-Wing ("tap the Touch Screen": the item tap on ZR / minus covers both).
- File select (console runs 460-467, side by side and single screen): A, D-pad, X, Y, L, R do not
  reach a file's options button; on a file's own screen Copy and Erase take only a touch (A and the
  D-pad do nothing there, B goes back). The questions after them ("Copy this file?", "Erase this
  file?") and the choice of the file to copy over take the D-pad, A and B.
- Now: a left stick click on the file select touches the options button of the file the cursor is
  on (its dark red brackets; nothing on an empty file or the back button); on the file's screen X
  touches Copy and Y Erase (the game still asks first). Single screen shows the file's screen
  (new kind BK_INFO: orange frame, light sheet) and the list of files to copy over (the source
  row is white) by themselves; it now waits 30 pictures instead of 10 before going back to the
  top screen, as the fade between a file's screen and its question took longer and the top
  screen came up for a moment (run466); a scene change still ends it at once. Run467: Erase and
  Copy each up to their question and cancelled with B, the bottom screen shown throughout;
  run468: the usual start into the course unchanged.
- Binoculars: Zoom In/Out on the bottom screen, but R held zooms as well (11-19). World tabs: a
  shortcut only; the start pipe and the map's edge lead between worlds. Pause menu, Game Over
  menu, dialogs: buttons.
- Not reached: the photo album (a Toad House in World 3; world_swap "3 1 3" swapped the table, 8
  values, but the game still started the old course) and StreetPass (no other consoles to meet on
  the Switch). The pointer (right stick held in) stays for them.
- Build on the dev SD (byte-checked), save, settings and burst.txt equal to the restore point after
  every run. Personal zip 0.9.34.

## 2026-11-22 (day): the bottom screen without the touch screen

- Console run456 (side by side, to see the bottom screen): in a course it shows the item box
  (ZR / minus already) and two arrow buttons that turn the camera (the right stick does that).
  The pause menu and its "Return to course selection?" take A and B. The World map's bottom
  screen: world tabs (a shortcut; walking off the map's edge goes to the next world, R does not
  switch tabs), course info (display only), and later in the game the Mario/Luigi button.
- The Mario/Luigi button is the one thing found that only a touch reaches: a left stick click on
  its own (released without the right stick, so the screenshot combo is untouched) on the World
  map now touches it (LayoutData/ButtonLuigi: 48x48 at 132,-72 from the centre, the bottom
  screen's 292,190; the item box's layout gives 160,128 the same way, where the ZR tap works).
  The map is told by its bottom screen (light strip at the top, a coloured panel, the light HUD
  bar at the bottom; not any of the other kinds). Console run457 (single screen): in the course
  "not the World map, nothing done", on the map "World map, Mario/Luigi button touched". The
  change of character itself is not tested: Luigi is not open in any save here.
- Not reached yet and not checked: the Toad House photo album (PhotoAlbumMenu: pages, save to
  SD, back) and the StreetPass screens; the touch pointer (right stick held in) covers them.
- Build on the dev SD (byte-checked), save, settings and burst.txt equal to the restore point.
  Personal zip 0.9.33.

## 2026-11-22 early morning: camera up/down, the bottom screen audit

- User (console, d3d7211): waterfall now right, plant shadow right, no scrolling faults seen,
  landing smoke fine.
- Right stick camera: up and down the other way round at the user's request (main_nx.c, after
  the menu's "Camera direction"); left and right as before.
- User's standing goal: the port should never need the second screen; anything that does gets a
  single-screen route. The game's touch layouts (LayoutData): ButtonItemStock (item box: ZR
  already), ButtonLuigi (Mario/Luigi switch on the map, later in the game), CameraMenu (in-course
  camera and gyro buttons: ChangeCamera, ChangeGyro), PhotoAlbumMenu (Toad house album: pages,
  save to SD, back), ButtonBack, StreetPass screens, Cursor. Which of these also take buttons is
  not known yet; each one without a button gets one (or a port-menu entry), the pointer stays as
  the fallback.
- "TOO BAD!" screen (in-between pictures made, about half shown): a PC run to reach it went to the
  game's opening instead (that save starts a new game). Console runs 454 and 455 (W1-3, Mario
  walked into the piranha plants until a life was lost): the five seconds holding the loss and
  the "TOO BAD!" screen had 149/149 and 141/141 in-between pictures shown, 16.7 ms apart; the
  only late picture is the game's own 220 ms frame at the course restart. The earlier "280 made,
  114 shown" covered a 14 s stretch with a burst saved in it: saving a burst stalls the screen
  output (1.4 s and 6.1 s in run455, "319 made, 93 shown") while the game goes on. Run455's two
  bursts have no picture equal to its neighbour. Not a fault of the port; closed.
- Camera, console run454: right stick up now lowers the camera (looking up toward the sky).
- Build installed on the dev SD (byte-checked); the user's save had changed since the last
  restore point and was taken as the new one before the tests; save, settings and burst.txt
  equal to it after both runs. Personal zip 0.9.32.

## 2026-11-21 after midnight: the waterfall's flash, not yet found; a flash catcher

- User: the plant's shadow is right; the middle of the waterfall still flashes about every 5 s
  ("the animation being refreshed"). Run441: two bursts (nothing in their 24 pictures) and two
  frame captures.
- The captures, replayed with a test hook that moved one draw's texture row: the falls (draw 29,
  rows c12 and c18, starting over every 2 s by 1 and by 2) come out the same picture through a
  forced restart with the rule, and differ without it. Draw 3 (a 128x32 sheet, c12 going down a
  hundredth a frame) has its row among three that pass as a rotation, so no slide rule saw it; but
  moving its row changes no pixel of the PC picture. The rule now also takes such rows (values
  under 16) and a restart by a half; whether that is the flash is not known.
- Test tools on the Switch, burst.txt's third number (a sum) and fourth:
  1 the draws of a burst's in-between pictures (interp_draws.txt, binary; scratchpad ilog.py);
  2 a burst when a texture row starts over by 1.2 or more (after 45 s);
  4 the flash catcher: every output picture into a ring of 24 (no cost seen: 60 pictures a second,
    spread 0.3 ms), a picture that stands apart from both neighbours in 40 or more of 2400 cells is
    saved with the 10 before and 13 after it (burst files, eight a run) and the draws of the last
    15 to 36 in-between pictures; the right stick saves the ring as it is. The pause menu coming up
    sets it off too.
  fourth number: MSR_INTERP_OFF's sum.
- Installed with burst.txt "-1 24 4" for the user's next visit to the waterfall (theirs was
  "-1 24": scratchpad burst_user.txt). Personal zip 0.9.30.
- The flash catcher as first made went off on anything that moved (the camera most of all): the
  user's run446 had its eight files gone by 85 s, before the waterfall. Now the right stick arms it
  for 20 s (the user stands still first); a cell must stand apart by 40 and twice what its
  neighbours differ by. Console, standing 20 s armed at W1-3's start: nothing kept, 17 cells at
  most. One real find among the false ones (run448, file 3): the picture in which Mario lands has
  some of the landing smoke missing and Mario in another pose. Open.
- Lost: the scratchpad copies of the first two of the eleven captures (u3, overwritten by a
  download; not on the SD any more). The replay set is now run441's two (waterfall) and the nine
  others. The scratchpad's volume ran full once (16 GB of bursts); a restore's compare failed for
  that reason and was done again after making room: save, settings, burst.txt and the build as
  they should be.
- The waterfall's flash, found (user's run451: catcher armed twice at the waterfall, five rings
  kept, each with a picture whose falls stand at another place in their flow). The draws kept
  with them: the falls (draws 29 and 30) have three texture rows starting over together every
  2 s: c12 (0 1 0 t) by 1, c18 (0 1 0 t) by 2 and c15 (0 3 0 t) by 3. The first two went through
  the wrap; c15 has a 3 on its axis, was no "unit" row and no value under 2.5, and was blended
  to 1.47: half a picture off. The user's "every 5 seconds or so" was every 2.
- Now: a row with one value on its axis, of any size, the same in both frames, whose fourth
  value (under 16 in both) steps by more than a half: near a whole number or a half it goes on
  through the wrap, else (not in a rotation) it stays as in B.
- PC, the waterfall capture with the three restarts forced on draws 29 and 30: the in-between
  picture is the same as without a restart (0 pixels differ); with the slide rules off 6544 differ.
  Console: not seen there yet (no falls in view near the start; the flash catcher armed there with
  the rules off kept nothing). Installed, burst.txt back to the user's "-1 24". Personal zip 0.9.31.

## 2026-11-20 early morning: live PC runs find what the looser pairing broke

- Live runs on the PC probe (the intro cinematic and the title demo, every picture written:
  `MSR_INTERP=1 MSR_FRAME_EVERY=1 MSR_FRAMES_AFTER=<s>`) are scored by how much of an in-between
  picture lies outside what its two frames span. The night's looser rules had faults the eleven
  captures did not show; test switches `MSR_INTERP_OFF` (a sum: 1 rotations, 2 slides, 4 all looser
  pairings, 8 slot shifts, 16 far particles, 32 sprites without depth, 64/128/256/512/1024 each
  pairing pass), `MSR_INTERP_SKIP=a,b,c,d` (draws left as in B), `MSR_INTERP_DRAWS=N` (one
  picture's draws) and `MSR_INTERP_OUT=picture,draw` (what its registers became) found them.
- Light streaks in the intro, one picture every 21 frames: a batch that gained a particle. A
  place row's fourth value is a register number and was blended (14 > 18.5); the rotation pass
  took A's rows without the slot shift or the "A read it too" test, and turned the new particle's
  texture matrix towards a leftover. A particle whose place stays as in B now keeps all of its
  entry; the register before the first particle (c5) no longer passes the speed test; a shift of
  slots with the count unchanged is found (shares of kept third rows compared, the cost eight
  times lower).
- Title demo, black ground for one picture: the "another shape in the same place" pass after a
  draw had come or gone earlier in the frame. It now needs its neighbours paired in their own
  places and B's signature new.
- Storm scene: the "another size" and "another texture" passes took other effects' batches
  (nearest free within 4 places). Size: the draw in its place among those the same but for the
  count (or at its index); texture: models only, and near.
- Three look-alike draws (the light shafts, one model at three sizes): the nearest of A was
  another's; the one in the same place in their order is taken when about as near. Stray values
  over 1e9 no longer count in the distance.
- A block's hit flash getting its second particle, a pale stretched rectangle: registers c4 to c7
  stay as in B when a batch's count changed.
- After: intro worst picture 9.6% outside (was 26%), title demo 6.5% (was 35%), the rest chaotic
  scenes; the eleven captures as before.
- Console: not run. At 04:40 the screen showed a USB file transfer tool this work did not start
  and a first test start was closed from outside after 5 s: the console was in use. Note: an empty
  title id is also what an applet-mode homebrew gives; the screen must be looked at as well.
- Console, 06:52 to 07:00 (free again): W1-3 bursts at 48 s (run433) and 53.5 s (run435): 24
  pictures each, every picture as far from its neighbours as the others (no picture stands out,
  none equal to a neighbour), receipt 150/150 and 151/151 blended, 0 mostly unpaired, 0 equal to
  their frame. Build installed on the dev SD (byte-checked), burst.txt back, save and settings
  equal to the restore point.
- Seen, not from this work (run434, and br19/br22 of the evening before): on the "TOO BAD!" screen
  the in-between pictures are made but not shown (280 made, 114 shown), every second picture is the
  one before. Open.
- Evening, the user's run436 (two right-stick bursts and a 30 s video, W1-3). Plant: one picture
  of the burst (11 of 24, where the head turns back) has the shadow at about half the size of its
  neighbours; no capture of that frame pair, not found. Waterfall "a slight glitch in the middle
  about every 5 s": not in the burst's 24 pictures. The receipts show texture shifts that start
  over after two pictures ((0 1 0 1.9661) > (0 1 0 0)); the slide rule only went through a wrap of
  one and left those as in B (the water standing still for a picture every 2 s), and a wrap with
  values over 2.5 was blended as a plain number (half a picture off). Now a row (unit axis, t)
  whose t steps by nearly a whole number goes on through the wrap. Captures as before; W1-3 burst
  at 48 s (run437) clean; installed. Whether this is the glitch the user saw: not confirmed.
- Night (console free): the plant shadow found. Test tool: burst.txt "T N 1" keeps, for the
  in-between pictures of a burst, every paired draw's rows in A, in B and as drawn (binary, in
  memory, written at the burst's end as interp_draws.txt in the run folder; a text log of the same
  slowed the in-between pictures so that every picture was shown twice). The console was steered
  to the two piranha plants at W1-3's start (scratchpad play.sh: pause between steps, bursts by the
  right stick).
- Measured: in single in-between pictures the head's shadow is gone (dark pixels under a plant
  4683 > 3759 > 4767). All shadow draws paired in place and blended exactly halfway; one of them
  had its matrix turn 118 degrees in a frame (the head snapping round). That matrix is a rotation
  with a size per axis (columns 30, 270, 100): its rows are no rotation's, the rotation pass
  passed it by, and blended as plain numbers the volume collapsed halfway.
- Now: three rows whose columns are square to each other, of the same lengths in A and B, turned
  15 degrees or more, are blended as a rotation (columns made unit, blended, made square, sized
  again); past 140 degrees B's stays. Console (run440, four bursts): the shadows change evenly
  (worst dip 32 pixels, was about 1000). Captures: c8 and c9 (plants) changed slightly, the rest
  as before. Installed; personal zip 0.9.29.

## 2026-11-19/20 night: captures replayed on the PC; particle batches, shadows, swapped meshes

- A capture holds two consecutive frames. `MSR_INTERP=1 MSR_REPLAY=<capture> sm3dl_probe extract
  <run>` now makes the in-between picture of the pair on the reference renderer
  (frames/top_1.png, interp_00001.png, top_2.png) and, with `MSR_INTERP_DRAWS=1`, logs every
  draw's partner, the registers that differ and the rows kept as in B (msr_replay_gx,
  interp_replay_begin). The user's eleven captures (waterfalls, piranha plants) are the test set;
  nothing here needed the console.
- Waterfall "sides": foam, batches of eight particles (entry 0, 48 vertices). Three faults:
  the batches were "too different" from themselves (every particle falling 50 to 76, stray values
  in x of the second row) and unpaired; a batch whose number of vertices changed had no
  signature in A; and a place that went 60 was kept as in B. Now: batches are paired by their
  place among the draws of their signature, or with the draw in the same place; a batch of another
  size by a signature without the count (only the registers both read are blended); a far place
  is blended when a row of its entry points along the way it went (either sign: the foam's row
  is where it came from); a stray component alone is left as in B.
- The far-place rule now applies only in particle batches (6 vertices each, entry 0). Elsewhere it
  hit shadow volumes: their matrix is scaled by a hundred and sheared, two of three rows stayed
  as in B when a plant swung: the shadow sheared and stepped (the user's "shimmering around the
  plants", "shadow at 30").
- Slots moving up in a batch (dust, the plant's smoke): the shift of whole slots (-2 to 2) that
  keeps most particles' third row, or brings them nearest, gives each particle its partner; one
  with none stays as in B.
- The plant's head opening its mouth is another mesh (1224 and 1422 vertices, own buffers) or
  another first texture: paired with the draw in the same place of A (same program and target,
  A's own signature gone from B), or by a signature without the texture.
- The interface is the draws after the last depth-tested draw when replaying a capture (no
  camera there).
- All eleven captures: no unpaired draw but new batches; pictures sane.
- Not yet run on the console (in use until about 02:40); a one-shot timer is set.

## 2026-11-19, last: particles that go far

- User on b570dab: waterfall still glitching; asked about the dust (not done until now).
- Their receipt at the waterfall: "far place, kept" c26/c35/c44/c53/c62, e.g. (-1887.6 -9322.1
  -8971.4 50) > (-1886.8 -9396.4 -8971.8 50): the foam falls 74 a frame, over the 60 that marks
  a slot holding another particle. So it was kept as in B.
- Now: a place that went 60 or more is still blended when one of the entry's next eight rows
  points the way it went (its speed; the units differ: a mist particle goes 18 a frame at a
  "speed" of 82) and it went no further than twice that row's length.
- Tried and removed: giving such a row a partner from another slot of A (nearest place, nine
  registers moved together), for dust whose slots move up. It ran while the user watched a test
  run: "major glitching". Draws that are not particle batches have far rows too. Needs the batch
  recognised first.
- Two W1-3 bursts (walking, the fall): evenly spaced, nothing misplaced; 40 to 200 particles a
  5 s "blended by their speed".
- A command that dies mid-run leaves the test game open on the console with the test save in
  place: seen by the user twice today.

## 2026-11-19 late night: world sprites without depth testing; fast-turning objects

- User's session on 5a54b58: 4782 in-between pictures blended, 62 mostly unpaired (scene changes),
  73 equal to their frame (still screens). Better, but the waterfall's sides still glitch and the
  piranha plant's own motion "feels off".
- Waterfall: the capture's draws 17 and 18 (the water) pair and blend. Beside it, draw 64: a
  particle batch (entry 0, 18 vertices, texture 32x256, sizes about 1000) drawn with depth testing
  off. The rule "without depth testing the draw stays as in B" was meant for the interface; it
  now applies only to the draws after the last one made with the world camera (g_hud_from).
  In the old burst, with the camera still, the edges stepped 0/36 while the water stepped evenly.
- Plant: in the user's burst its head holds one pose for two pictures while turning about 90
  degrees a frame. Its draw was "too different" (bones in the model's own space, so the turn
  outweighs the rest). A far draw whose nearest partner has no rival (none, or the next is twice
  as far) is now paired, once at least half the frame pairs strictly (not at a cut).
  W1-3 run: 20 to 25 such draws a second, pictures evenly spaced, nothing misplaced seen.
- Not seen by me: the waterfall and the plant themselves.

## 2026-11-19 night: whole pictures left unblended; what a draw's shader really reads

- User: "not much has changed", objects still feel wrong, waterfall unchanged. Their bursts near
  the fire piranhas: now and then one or two in-between pictures in a row equal to the next frame
  (differences 10.4 2.1 10.4 1.3 among sixes).
- New receipt line "in-between pictures by outcome" (blended / mostly unpaired / equal to their
  frame) with details of the first 40 unpaired ones of 100 draws or more. My W1-3 run: about 3 to 8
  mostly unpaired pictures in 6 s of play, around the moments things come into view.
- Cause, again leftovers: `own` (direct reads plus the table's first entry) still held particle
  places and stray values (1e33) for the scenery's shaders, whose branches read some registers only
  for some materials. Read off the program, the set of registers a draw uses cannot be right.
- Fix: the draw's shader is run on the CPU on up to eight of its vertices and the float uniforms
  it reads are noted (pica_shader_reads, pica_draw_reads), kept per kind of draw (signature,
  program, bool uniforms; 2048 slots). About 180 such runs a second in play (dynamic draws), no
  change in the game threads' load (35%). Also: a draw that is the only one of its signature in
  both frames may be judged by its direct reads alone.
- Same run after it: 0 mostly unpaired pictures in play, burst evenly spaced, coins turn a little
  in every picture.
- Wrong on the way: the waterfall's edges are not its scroll values (those were always blended:
  c12, c15, c18 step 0.017 to 0.05 a frame). Draws 17 and 18 of the capture are the waterfall
  (three textures); why their edge layer stepped is not shown yet, the pairing is the suspect.
- tools: scratchpad capu.py reads a capture's two frames into per-draw uniform lists (command
  buffers jump into VRAM: record 7 is needed).

## 2026-11-19 evening: waterfall edges, spinning things

- User's bursts at W1-3's goal: the waterfall's middle scrolls 5 to 6 rows per output picture, its
  edge layers 0, 13, 0, 12: the edges stepped 30 times a second. Their shift went a tenth of the
  texture or more per frame, which the "small value that jumps" rule kept as in the new frame.
- The rule now keeps only steps that are whole sixteenths or thirds in every component (a sheet's
  cells); other steps are blended, a wrap (1 to 0) blended through, any other step over a half
  kept.
- Rotations are blended as rotations (rows blended, made square, lengths restored) once they turn
  15 degrees, and B's rotation is kept only past 140 degrees. Before, anything that had turned 60
  degrees kept B's rotation and only its place was blended: coins turned 30 times a second.
- burst.txt in the game folder also turns on a list of the registers each rule took (receipt).
  W1-3's start: the kept "far places" are the particle batches (c17 place, c18 life and size, one
  particle per table entry): a slot holds another particle in the next frame.
- Not confirmed by me: the waterfall (not reachable by script), the fire piranha's fireballs.

## 2026-11-19 later: in-between pictures, scenery left unblended

- User: the 60 fps "isn't perfect", frames can be felt when the screen scrolls. A burst of 24 output
  pictures in W1-3 (walking forward off the start platform) showed it: for stretches the pictures
  came in near-identical pairs (difference 6, 0.5, 6, 0.5), the characters blended and the camera
  and scenery not, then evenly spaced again.
- Cause: the scenery's shader reads its matrix through an address register, so every register from
  the table's start counted as used by the draw. The game uploads the whole table before each
  draw, with other objects' matrices left in the entries the draw does not use. Those leftovers
  differ from frame to frame, the draw scored 0.14 to 1.0 against a limit of 0.12 ("too
  different") and was left as in the new frame.
- Fix (interp.c): each draw also keeps `own`, the registers read directly plus the table's first
  entry, and the distance is the smaller of the two measures. Same run after it: 5.6 6.0 6.0 6.1
  6.0 ..., every picture halfway.
- A first attempt (table entries written last before the draw) did nothing: the leftovers are
  written with the draw's own entry.
- Still as in the new frame: particles whose slot holds another particle in the next frame.
- Open: the waterfall's edges at W1-3's goal (user's clip shows a ragged, changing fringe); needs a
  frame capture there. burst.txt "-1 24" is on the dev SD for that (right stick click).

## 2026-11-19: binoculars slowdown found and fixed

- The user's session (W1-3 and the W1 castle binoculars): 14 pictures a second at full zoom, game
  threads 90% busy, GPU nearly idle, at 2x as well as 2.5x. The receipt's per-draw line showed the
  cause: "widescreen class" 232 us a draw (2.7 normally).
- Cause: the widescreen rule for a narrow camera (projection x scale over 5: the World map's item
  box item, moved out with its HUD ring) ran `pica_draw_side_weight` for every draw of that camera,
  48 vertices through the vertex shader on the CPU. The binoculars zoomed in are a narrow camera
  with the whole course drawn through it. Things near the picture's sides could be moved as well.
- Fix (dk_pica.c): the rule only runs while that camera has at most 12 draws a frame (this frame
  and the last).
- Scripted check (W1-3 by world_swap "1 3 3", onto the pad, R held, panning): 60 pictures a second,
  game threads 23-27% busy, widescreen class 9 us a draw.
- Left: while panning fast at full zoom some in-between pictures are left out as scene changes
  (11 in 5 s), each one a 33 ms step. Not heard by script: whether the music still restarts.
- Fire rooms, goal pole, fire through walls: fine in the user's session.

## 2026-11-18 afternoon: CPU clock test

- The menu's "Stock" CPU clock only leaves the clock alone. On the dev console an overclock service
  holds it at 1785 MHz either way, so "Stock" and "Boost" measured the same there.
- New test option `cpu_mhz.txt` (a clock in MHz in the game folder): set at start and checked on every
  pass of the main loop. The service put 1785 MHz back about 3.4 times a second and the option set
  1020 MHz again each time, so the run was at 1020 MHz nearly all the time.
- Test course at 2.5x fixed, 1020 MHz: game threads 53-55% busy (34-36% at 1785 MHz), 60 pictures a
  second with no late pictures in steady play. The two one-frame stalls of the run (probably the course
  restarting after a fall, 14 small reads) took 350 ms instead of 220 ms.
- Not measured at 1020 MHz: the castle fire rooms, the binoculars, load times.

## 2026-11-18 (midday): in-between pictures made and not shown; automatic resolution; 3x

- Correction: the receipt's "GPU time: draws" IS the GPU's time in the game's draws (marks at the
  start and end of every command list, flush(): the time between lists is not counted). What made
  it look independent of the resolution was the per-draw overhead removed this morning (table
  uploads and barriers); since then it grows with the size (2.5x 2850 ms, 3x 3600 ms per 5 s in
  the test course). The note of this morning that it "includes the GPU waiting for the CPU" was
  wrong, and so is that sentence in the 0.7.0 release notes.
- Bug found at 3x: for 15 s "150 in-between pictures made, 0 shown" (30 pictures a second, every
  picture counted late; taken at first for the World map being too heavy at 3x). The game shows
  its top pictures from three buffers in turn and in some rhythms shows a picture a frame after
  drawing it; the single in-between slot then held the next frame's picture already. Each top
  buffer now has an in-between slot of its own (dk_pica.c g_is, four at most), given up when the
  game draws the buffer again (interp_new_hook); six large top pictures are kept instead of four.
  Not reproduced on demand (one run in three before, none in five after); the receipt's
  "no in-between picture for ..." lines stay to show the reason if it comes back.
- With that fixed, fixed 3x holds 60 through the test run, World map included.
- Automatic resolution: a step up was allowed only if busy x (pixel ratio, 1.44 for 2.5x -> 3x)
  stayed under 65%, so after a step down it did not come back above 45% busy. The growth is now
  measured at each change (r_est, 1.17 to 1.25 seen) and the limit is 85%. Tested with drs_test
  thresholds: steps down and up as meant, the back-off holds, no extra late pictures.
- The game's core, further: sending the fragment uniform block only when it changed (40% of the
  draws) made no measurable difference and was taken out again. What is left per draw (vertex
  copies 4.8 us, setup 3.0, widescreen class 2.7, commands 2.3, shaders 1.1) is each a percent or
  two of the core at most.
- settings.ini "scale" is an index (0 1x, 1 1.5x, 2 2x, 3 3x, 4 2.5x).

## 2026-11-18 (late morning): the GPU's time per draw, the game's core again

Asked by the user: cheaper in-between pictures on the GPU, and less work per draw on the game's core.

- Measured first (gpu_profile.txt, fixed sizes): in the test scene every draw goes to the main
  picture (no off-screen passes to reuse), and the GPU's time hardly changed between 2x and 2.5x:
  the cost was per draw, not per pixel. The receipt showed 40500 barriers per 5 s for 58000 draws.
- Cause: the game loads other lighting tables for other materials inside a frame (13.8 million
  table words per 5 s, half of all command words), and the renderer uploaded the whole table image
  (51 KB) between two full barriers at every change: about 19000 times per 5 s. Now each set of
  tables keeps an image of its own (32 kept, found by a hash of the rows that were written; dk_pica.c
  lut_update, sw_light.c pica_lut_dirty): 0 uploads, 18000 binds, barriers 40500 -> 2400. The
  screen output's wait for the GPU fell from 4340 to 1570 ms per 5 s.
- Descriptor sets (four images, four samplers) are kept for good in a hashed table of their own
  instead of 16 per piece of the dynamic area: a draw's descriptors 6.5 -> 0.7 us. A replayed
  draw reuses its record only while its table set is still the bound one.
- Command lists: whole commands of lighting table words, vertex float uniform words and plain
  registers run in short loops (pica_run_list); table values come from tables instead of two
  divisions a word. Command lists 1190 -> 816 ms per 5 s.
- Same scene, fixed 2.5x: game threads 42% -> 34% busy (63% two days ago), GX commands 1230 ->
  824 ms per 5 s, the in-between thread 1090 -> 891 ms. Pictures the same (differences only in
  animated things and the timer); moving run: no errors, no flash frames.
- 3x (scale=3 in settings.ini: the value is an index, 0 1x, 1 1.5x, 2 2x, 3 3x, 4 2.5x) holds 60
  inside the course now, not on the World map (104 late pictures in 5 s): 2.5x stays the default.
- Note: "GPU time: draws" counts from mark to mark in the command stream, so it includes the GPU
  waiting for the CPU's next piece; it is not the GPU's load.

## 2026-11-18 (morning): a look at Okxmir/super-mario-3d-land-recompiled; texture decodes

- The user found github.com/Okxmir/super-mario-3d-land-recompiled (MIT; Windows, European game, a
  patch layer over the Clockwork runtime; title, opening, first map and early 1-1 checked by its
  author). Read for ideas only. Nothing there this port lacks: logic op 6 is handled here
  (dk_pica.c logic_op), its 60 Hz is a whole-screen shift, its Mii/StreetPass/microphone are stubs.
  One idea followed up: it decodes only the changed blocks of a texture sheet rewritten each frame.
- Meter "decoded again" (dk_pica.c, receipt): in the test scene the two decodes a frame were one
  64x64 ETC1 texture at 1F35DC80 whose 4 KB page the GPU writes every frame (not its own bytes).
  Now the last 256 VRAM writes are kept (g_wr) and a texture is decoded again only when a write
  since its decode overlaps its bytes: 300 decodes per 5 s -> 0, GPU "VRAM work" 383 -> 361 ms per
  5 s, 5% fewer barriers. Picture unchanged.
- Correction to the entry before: the build tested and installed at 05:40 was the one WITHOUT
  interp_shutdown / interp_latched (interp.c did not compile: interp_join used before its
  declaration; the build script's error went unnoticed and the older NRO was sent). Fixed; this
  morning's runs (run376 to run378) are the first with that code: quit clean, no flash frames.
  Check the NRO's time after every build.

## 2026-11-18 (early): in-between pictures on a thread of their own

Asked by the user ("do whatever is necessary to improve performance"). The replay that draws the
in-between picture ran on the game's GX thread right after the top screen's transfer and kept the
baton for 5 to 7 ms of every frame.

- gpu/interp.c: a thread (Switch: core 2, priority 0x2A, between audio and the shader compiler)
  draws the waiting picture. The GX thread hands it over after the frame's last live command, the
  bottom screen's transfer (`kick`); a frame with no bottom transfer hands over right after the top
  transfer (learned: 8 bottom transfers in a row make it expected again).
- Until the thread is done the PICA state and the renderer are its: `interp_join()` at the top of
  every live GX command (hle_hid_gsp.c gx_command), before a file read's invalidate and a capture.
  The latch only notes the GPU work up to the hand-over (dk_pica.c dk_kick / dk_latch).
- dk_pica.c: draw records in two banks by the window's number, so the bottom screen's draws do not
  take the top's records before its in-between picture is drawn; a change of size is never taken
  in the middle of an in-between picture and gives up the waiting one.
- main_nx.c: a new top picture whose in-between picture is not made yet waits a refresh (at most
  two); the screen output's queue waits for the in-between picture's fence. interp_sync.txt in the
  game folder keeps the old way. Receipt: "on their own thread: ...".
- Measured on the console, same scene (the 1-2 slot course, standing): game threads busy 63% the
  old way, 41% now; 150 of 150 in-between pictures shown, the game's commands waited 2 times in
  5 s (8 ms). Moving run (vidrun.sh): no errors, no flash frames in the clip.
- tohb.sh (scratchpad): the hbmenu host tile is looked for among the first three HOME tiles.
- Later the same morning: the thread ends at the quit (interp_shutdown); a top picture shown
  before any bottom transfer gives up its waiting in-between picture and the next ones are handed
  over at once (interp_latched). Meter "GX commands ... another game thread could have run": in
  the test scene 1220 ms of GX commands per 5 s, of which another game thread was ready for only
  250 ms: the game's main thread waits for its GPU commands, so drawing the frame's own draws on
  another core as well would shorten nothing while it waits. Not done.

## 2026-11-17 (night, 2): the game's core in heavy scenes

- User (run364): fire much better; where the frame rate drops the sound slows and the music
  glitches and repeats. Log: the castle's heavy scenes, 43,000 to 48,000 draws per 5 s, game
  threads 92 to 100% busy, every in-between picture late; GPU 80%.
- New meters (receipt "time per"): "command lists" (pica_run_list), "their matching"
  (match_sets), "draw records and blends" (interp_draw_pre), "draws in the renderer" (the draw
  hook), and the frame's own draws by phase like the replayed ones. A scripted scene with
  31,000 draws per 5 s: game threads 3,440 ms busy, of which command lists 1,460, in-between
  pictures 810 and their matching 300: three quarters is the port's drawing, a quarter the game.
  A frame's own draw 31.5 us (replayed 8): 18.9 of it making four image and four sampler
  descriptors.
- Descriptors: the last 16 sets are kept and used again while textures, sampler settings and the
  dynamic segment are the same: 31.5 -> 22.7 us a draw. snap_dist walks only the registers both
  draws use: matching 300 -> 200 ms. Game threads 70% -> 63% in that scene.
- interp_governor (main_nx.c): game threads over 95% busy for a second: in-between pictures off
  (the game and its sound keep their speed, 30 pictures a second shown); on again after 2 s under
  60% busy. Receipt lines "60 fps: ...". Not seen firing in the scripted scenes (63%).
- Left for later: the in-between picture drawn off the game's core (it blocks the baton for
  about 7 ms a frame); command list parsing (13 us a draw).

## 2026-11-17 (late, 2): flames in the wrong place, one scrambled picture

- User (run360, album 10:27 to 10:32): flames better, but on the World map the castle's torch
  flames flicker in wrong places (in front of walls, doubled), the same in the course; and at the
  goal pole one picture of scrambled HUD pieces in the middle of the screen.
- Flames: particles are drawn in batches, each particle's place (x, y, z, index), size and picture
  cell in three registers of its own (c8 to c10, c17 to c19, ...); a slot holds another particle
  in the next frame, and the blend put it halfway between two torches. interp_draw_pre: a
  register that is no rotation's row and whose x, y or z changes by 60 or more stays as in B
  (flames rise 15 a frame, torches stand 100 and more apart; w is left out: a projection-times-
  view row's shift moves that far with the camera, and the first try without that took 50,000
  registers per 5 s out of the blend). Console, eight map pictures at 60 and at 30 fps: flames in
  the same places.
- The scrambled picture: at an automatic change of size (2.0x to 2.5x there) main_nx.c went on
  showing "the last large picture" for up to 0.1/0.2 s, an image set up again at the new size.
  dkr_hires_gen counts the changes; both last pictures are dropped at one. Not reproduced by
  script, so not confirmed on the console.
- tohb.sh: the HOME menu orders tiles by last use; the hbmenu host (Sonic) is now found by its
  picture, first or second tile. mapshot.sh takes eight pictures and a settings file (SET).

## 2026-11-17 (late): fire in World 1's castle (open)

- User (run351, album 09:21 to 09:23): binoculars much better with the right eye left out. In
  World 1's castle fire bars and lava bubbles sit in a square patch that shows a lava-like
  texture, and some fire shows through walls. The user had seen it before tonight's change.
- Console, castle as the first course loaded (world_swap "1 2 7", the 20:33 save; scratchpad
  castle.sh): on the first load of the castle the fire bar was a band of squares at the start
  (378 on the clock) and round flames 5 s later; on later loads (shaders in the cache) no squares
  in view. Not yet explained: the user's squares stay for a whole 30 s clip. No draw of the frame
  samples a framebuffer (probe replay, MSR_DRAWLOG now prints texture addresses and blend).
- Frame capture: with in-between pictures a latch comes twice a frame, so a capture held half a
  frame; it now runs for three more latches. Replay: MSR_DUMPRT saves the top target at each
  display transfer.
- Cause found (console, six pictures of the castle's first seconds each): squares in half the
  pictures with HD textures on or off, none at 30 fps: the in-between pictures. The flames pick a
  cell of a sheet of pictures by a texture offset (probe MSR_INTERP_LOG: c10/c19/c28
  0.25,0,0.25,0.5 -> 0.5,0,0.25,0.5; texture matrix rows' w 1 -> 0.75), and the blend slid it
  halfway: four flames' corners. interp_draw_pre now leaves a register as in B when all its
  values are within 2.5, one changes by 0.1 or more and it is not a row of a rotation (bones and
  objects stay blended). Console: 6 of 6 pictures with round flames; a clip of 1-1 play looks as
  before. Fire seen through walls: not looked at yet.
- Test scripts now stop before touching any file when a title is running (the user was running
  another homebrew when two test launches were tried; their save and settings were put back
  unchanged and checked).

## 2026-11-17 (night): the game no longer builds the right eye

- Found with probe stack logs (MSR_CL_STACK: who submits each command list; MSR_CAM_STACK: who
  sets the world camera): command lists are submitted by a worker thread (loop at 0x10ABB4, handler
  table), so those stacks do not show the builder; the frame's draw is F_001CF3F0: left image
  (scene + 0x110, F_002E2FD4), right image (0x1CF49C to 0x1CF4CC: scene + 0x394, F_00221AD4),
  bottom screen (scene + 0x250).
- generate.py 0x1CF49C: with msr_no_right_eye the right block is jumped over. Probe, 75 s to 1-1
  and play, same input, on and off: 450 of 450 saved top pictures identical, command lists 14,769
  -> 8,512.
- Switch (on by default; right_eye.txt in the game folder keeps the old way), the same scripted
  play of 1-2 (run349 with, run350 without the right eye): game threads 2,100 -> 1,850 ms per 5 s
  (42% -> 37% of the core), picture as before. Installed on the SD.
- Test launch: the user's sphaira forwarder is now the HOME menu's first tile; tohb.sh steps to
  the second tile (checked by its frame) for hbmenu.

## 2026-11-17 (evening): map item box item beside its ring; user's notes

- User: binoculars fine (first console check of the gyroscope calibration fix); zoomed all the way
  in the game slows down; music stutters on leaving the binoculars in 1-3; on the World map the
  item is outside the item box again. Console offline: no logs read yet.
- Item box: seen in our own map pictures since the corner rule became all-or-nothing (0.9.12): the
  ring is no longer placed from the edge, the item (narrow camera, placed by its own middle) still
  was. pica_draw_side_weight now takes the place of the last frame's smallest HUD group around the
  item's middle, and only without one its own rule. Console (run348, test launch, the user's save
  and settings restored and checked): the item sits in its ring. Installed on the SD.
- The user's run347: "the stream read went back" every ~33 s in 1-3 is the tune's own loop (the
  BCSTM at romfs 0xBD5FA00: 4 channels, loop 9.4 s to 43.1 s), not a fault. Binoculars (200 to
  228 s): game threads 84 to 100% busy at 1785 MHz, frames of 33 ms, 520 draws a frame of which
  nearly half are the right eye's (built by the game, skipped by us). Normal play there is 63 to
  76% busy. The DSP timer fires at kernel calls, so with the game thread full the sound frames
  come in bursts: the likely stutter. The old test builds and burst.txt are off the SD.

## 2026-11-17: shimmer confirmed gone (0.9.17)

- User, on the TV in 60 fps mode: scrolling in 1-2 is clean and the butterflies in its last area
  look right. Cause: the far-turned rule left such draws out of the in-between picture, so they
  stood still for one refresh; they now keep the new rotation and take the halfway position.
- A clip from the Switch's recorder (30 s, every other frame) goes to the user with each such test.
- Still on the SD to remove (console was offline): /switch/sm3dl-old-0.9.8, -0.9.10, -0.9.11.nro
  and /switch/sm3dl/burst.txt.

## 2026-11-16 (day): shimmer, the user's clue; the port menu's new look

- User: the shimmer was not there before the butterfly fix was tried (builds of 11-15, 19:49 to 22:32).
- Old against new, same inputs: the build before the butterfly work (b7732ad, with the burst capture
  added; its own shaders compiled on the console, since the pack in build/ is made from today's
  shader) and today's, both at 30 fps, World 1-2's start, 24 output pictures each. Same game frames
  line up; they differ as much as two runs of the old build differ from each other (animated
  things), plus one or two levels all over walls and floor (the lighting and fog changes). So the
  renderer draws that scene the same; what changed for it is in the in-between pictures.
- The far-turned rule (the butterfly fix) left such a draw wholly as in the new frame: it stood
  still for a refresh while everything else moved on. In play 150 to 300 draws per 5 s take that
  path (receipt), up to 1800 on some screens. Now such a draw keeps the new frame's rotation and
  takes only its place halfway (the rotation rows' fourth value blended). Test switch 16384
  (dbg.txt) leaves those draws out of in-between pictures, to see which they are: in 1-2's first
  two areas none was on screen in the bursts taken (Mario, Goombas, the spiked ball, coins all
  stay). Not shown to be the user's shimmer; butterflies not looked at again (1-2's last area).
- For the user to compare: the builds of 11-15 18:54 (before), 20:11 and 20:38 put on the dev SD
  card as /switch/sm3dl-old-0.9.8.nro, -0.9.10.nro, -0.9.11.nro.
- Port menu drawn like the user's other ports' quick menus (mk9-nx, Shaolin Monks NX: a rounded
  see-through window on a dimmed picture, system font, centred title, value at the right, the
  chosen row on a bar, hints below, a light blue counter on a dark pill): port_menu.c draws it
  into its panel with alpha (FreeType on the shared font), main_nx.c draws panel and counter as
  blended quads (hud_fsh.glsl mode 5). Pages: Quick Menu (Resume, Display, Performance, Controls,
  Cheats, Restore save backup, Show FPS). Console run 345: every page as intended.

## 2026-11-16 (night): the hunt for "shimmer while scrolling" (World 1-2)

- User: noticeable shimmer only while the picture scrolls, easiest to see in 1-2; 30 fps, FXAA off and
  2x/3x did not change it. Not reproduced yet. What was measured on the console, from lossless bursts
  of consecutive output pictures (new: burst.txt, below) at the start of 1-2 and further in:
  the scroll is even from picture to picture (6.2 6.1 6.2 6.2 6.4 ... px, in-between pictures at the
  halfway place), brightness and detail do not alternate between real and in-between pictures, walls
  and floor laid over each other after the scroll differ by under 1 level (no texture crawl; the HD
  textures are magnified there, so "Smooth textures" changes nothing in those places), no draw stays
  behind unblended, and every picture is on screen for exactly one refresh, handed over 3.3 ms after
  it (new "display:" line in the report). The yellow floor marks in 1-2 are the texture, the same in
  every picture; the game uses no depth offset (scale -1, offset 0 everywhere).
- Found on the way: in-between pictures were left out in ordinary play when many new things came
  into view at once (92 draws, 48 blending, 40 new: under the 60% rule), a 33 ms hitch every few
  seconds of running. Draws without a partner are only drawn as in B, so the rule is 35% now; the
  left-out frames that remain are pipes, course starts and loads. Each one is in the receipt.
- burst.txt "T N" in the game folder: N consecutive output pictures (rows 120-599, raw BGRA rows
  bottom to top) from T s, or with T < 0 at each press of the right stick alone (four a run).
- Port menu: Smooth textures (mip levels and anisotropy for the 3D scene's textures the game samples
  without mips), on by default; same GPU time in the runs compared.

## 2026-11-14 (night): birds, right stick camera, item box, Miis, 3D guide, rumble and motion

- Title birds popping in and out (user screenshots): they sit at the widescreen edges, which the game
  culled with its own 5:3 view. The world camera (F_002DC614: frustum set by F_002958F8, then the eye
  matrices) now gets 16/15 the width before its matrices are built (pre-patch 0x2DC68C), so it draws
  and culls the wider view. Its draws are told apart by their projection in vertex constant c87
  (x scale 2n/(r-l)) read directly by the shader (interp.c pica_vs_reads); all other top draws are
  squeezed as before. Probe: 8.4k world vs 3.2k other draws per second on the title; console runs
  189-191: logo, HUD, map item box and letterbox unchanged, the edge bird drawn.
- Right stick camera: the course camera's sideways turn (F_00140408 eases a value toward a target,
  +-30 from the D-pad, and turns the camera by it every frame: a turning speed; let go, the game's
  camera swings back behind Mario) gets the stick's tilt added (pre-patch 0x140460), together held to
  the D-pad's 30: an analog D-pad. A first version kept a fixed angle there (Free mode): the camera
  kept turning and Mario left the picture (user; console runs 205-209). Port menu Controls: on/off,
  reversible. Found by memory diffs on the probe (+30 / -30 with the D-pad held) and a value watch
  (MSR_WRVAL, the probe's write watch build). Console runs 193, 205.
- Item box cheat: the box HUD (vtable 0x3C9D48, recorded when F_00158A00 makes it, 0x158A38) is
  refilled on the game's thread (from the camera step, 0x140408) about a second after the item is
  used: live +8 written and F_0015897C(hud, item) shows it with its own animation. Probe and console
  run195 (1-2: Fire Flower used twice, back each time).
- 3D guide: besides its appear (0x12CC84), the GuideView3D layout was shown by F_0012CCB0 (course
  starts), its update F_0012CD38 and the D-pad 3D mode change in F_0012CEA8 (0x12CF30, 0x12CFFC): all
  skipped now (found with a first-writer trace, MSR_WRNEW). The 3D mode change itself is kept.
- Miis: with the Mii Data archive on, 11 returns to course selection on the console (runs 196, 197)
  without the crash that hit 5 of 6 runs before; the crash was in layout animation, most likely the
  guide layout half started by the earlier appear patch. The archive goes back in the personal zip.
- Launch: the 512 MiB guest window is reserved first thing in main(); when the game the homebrew menu
  came through has no room for it, an error message says so (it used to crash on exit). Test scripts
  check the run's receipt and retry.
- Rumble: the game's sounds match on the probe (SeOjBoardBreak, SePmDamageS, SeOjKickKouraKicked, ...);
  on the console a test rumble (rumble_test file) is sent with result 0. Motion: the accelerometer
  reads 0, 0, -512 (console lying flat) and the game turns both sensors on (receipts).
- RomFS cache: up to the whole RomFS (286 MB of 2343 MB free heap) and, on the Switch, read ahead by a
  low-priority thread from the first read (6.6 s for all of it, console run208); course loads after
  that read nothing from the SD card (file reads 0-1 ms per load window, were 0.5-1.1 s).
- Performance, the cause and the fix (runs 219-222): the renderer handed its recorded draws to the
  GPU every 256 draws, more than a whole frame (about 120), so the GPU sat idle while the game ran
  and got the frame and its in-between picture at once at the end: the in-between was late. Now every
  32 draws or 2 ms. 1-1 at 60 fps, automatic resolution off: 2.5x 1-8 late per 5 s (was 30-77), 3x
  1-11 (GPU about 90% busy). The automatic resolution now goes down over 92% busy (was 80%) or over
  75% with 3 late in half a second (was 2); 3x with it on stays at 3x but for a moment.
- Performance, measured (runs 211-218, 1-1, automatic resolution off): GPU draw time per 5 s is 2.5 s
  at 1x, 3.0 s at 2x, 3.5 s at 2.5x: hardly the pixels. At 2.5x and 30 fps: 1.8 s and about 1 late
  picture per 5 s, against 30-77 at 60 fps: the in-between pictures double the work and run late.
  Tried without gain: the draws' uniforms through the ring memory instead of inline (no change), GPU
  sync Lean (no change), and showing every picture one refresh later from a queue (worse: the
  in-between pictures were still being drawn at their turn, the user saw heavy lag). All reverted.
- Performance: 2.5x with 60 fps in 1-1 keeps the GPU about 79% busy (draws 70%, VRAM work 9%) with
  8-77 of 295 pictures late per 5 s; the automatic resolution then holds 2.0x. The GPU profile spreads
  the cost over many fragment configurations (the largest 12%).

## 2026-11-13 (late night): 2.5x default, steadier pictures, title birds

- Default resolution 2.5x (port menu scale 4): the user found 3x dropping frames and lowering the
  resolution automatically while assets load. Run182 at 2.5x: no automatic drops, 1-11 late
  pictures per 5 s.
- Screen shake in single-screen mode: when a frame had no large picture the output fell back to
  the native one for a frame. The last large top picture is now held for 100 ms and the last large
  bottom picture (bottom view, HUD pieces) for 0.2 s (main_nx.c bottom_hires).
- Title birds (user report "not rendered properly"): console runs 183-187 (60/30 fps, HD on/off)
  against the probe's reference renderer. The eye is a set of triangles at the front of the bird's
  one 978-vertex draw, on its 16x16 ETC1 texture at 1F05DC80; the 16x16 texture after it (1F05DD00,
  all white) is the blink. With HD off at 30 fps the eyes and the blink show as on the reference;
  the translated vertex shaders match the interpreter on all 3.96 M vertices of the title (checking
  probe, every vertex). No defect found in still pictures; asked the user for a screenshot.
- Probe tools: MSR_PIXWATCH="x,y,t0,t1" logs every fragment at a render-target pixel and its draw
  (vertices, outmap, texture); MSR_TEXLOG=1 logs each new texture's address and hash.

## 2026-11-14 (night): playtest fixes

- User playtest (dev console run167, album screenshots): map item box Mushroom off centre, ground
  shimmer, the "3D" buttons at 1-1's start, bottom screen with the pointer at a course start.
- Widescreen back to the shader squeeze for every top draw (base.x 15/16): widening the cameras
  (aspect patch, now inert: msr_wide_aspect stays 1) left draws with the main projection but in the
  interface (the Mushroom; matched by their projection rows, then by depth test, neither enough)
  out of place. Edge rule: an orthographic vertex at |y| >= 0.97 stays, and a 3D one without the
  depth test (base.y; the course intro's letterbox bars, drawn with a perspective camera). Bottom-
  screen draws (viewport 320 at 0) and partial-viewport draws handled as before. Console r3l:
  Mushroom centred, bars full width.
- Sharp menus: the bottom screen is drawn into the top screen's scaled 240x400 target (rows 80-400
  in memory) and transferred from 80 rows in (in 019000F0, out 014000F0, flags 2004): its large
  picture is now made from that target too (K_HIRES with 320 rows; dkr_hires_bottom) and shown in
  single-screen mode. Console r3j: file select and pause menu sharp.
- Mip levels: every texture image has a full mip chain, made on the GPU by blits after each decode
  (tex_mips); where the game samples with mips (LOD register max level, parameter bit 24 the mip
  filter) the sampler uses them, up to that level. Against the ground shimmer.
- Second 3D guide (Guide3D, F_0031095C; appear F_0031088C) also returns at once.
- Pointer: holding the right stick in 0.4 s toggles it (a quick click while moving the stick did);
  logged ("pointer toggled").
- Map item box drawn as two rings (user): its outer ring is a depthless 3D draw near the right edge
  and the 0.97 edge rule left its right side unsqueezed. Edge rule now 0.999 for both orthographic
  and depthless 3D vertices; the letterbox bars still full width (console r3n), one ring.
- Single-screen HUD pieces (course bar, item box) drawn from the bottom screen's large picture with
  a linear sampler when there is one (were the native picture, nearest, scaled 1.5x: shimmer).
- Item box cheat: the item box HUD (F_00158A00) reads the item (F_002748EC: live +8, or the record's
  +8 when live +0x20 is 0) only when it is made, at a course start; writing the value back after a
  use leaves "NO ITEM" shown (console run178: live +8 rewritten at once). Refilling needs the HUD
  object's own item show path; open.
- Item box cheat: refilled only at the next course (the box's display follows the game's stocking
  routine, F_0018AD6C, not the value); open.

## 2026-11-13 (night 3): widescreen in the game's cameras, resolution rule, Miis

- Widescreen culling: the top screen's camera projections are built in F_001E4494 and F_001E4588
  (fovy from the camera, aspect the literal 400/240 at 0x1E456C / 0x1E4768, then F_00295524, a
  perspective matrix with the 3DS's screen rotation, and the frustum the game culls with). Pre-
  patches after the literal loads (0x1E44B4 s18, 0x1E4614 s21) multiply it by msr_wide_aspect (16/15
  with widescreen on). The vertex shaders now squeeze only orthographic draws (2D); the pack's 8
  vertex shaders rebuilt. Console run154: 1-1 and the World map framed exactly as with the shader
  squeeze (so both cameras go through these), the edges now drawn by the game itself.
- GPU: Lean sync (no L2 invalidate at barriers) is within 1% of Fewer waits in 1-1 (run155); nearly
  every draw already takes the early-depth path. Automatic resolution: the "late pictures" rule now
  needs 75% GPU busy (was 65%): in runs 107-141 its drops at 66-69% did not reduce the late
  pictures (they came from shader compiles and loads). World 5 run156: no drop, 1-10 late per 5 s.
- Miis on: tools/mii_romfs.py wraps the user's own CFL_Res.dat (found in their MKW project) into
  sys_0004009B00010202.romfs (0x1000 bytes, then a RomFS level 3 with the one file; one-bucket hash
  tables). Probe and console (run157): the game opens it, creates CFL_DB.dat (310,560 bytes) in
  save_ext7, the title screen offers StreetPass (the green button), 1-1 and the pause menu as before.
- Mii data on: a crash on the Switch (runs 158-164, crash reports) at the pause menu's "Return to
  course selection?", in the layout animation code (F_002B688C list walk reaching a freed node at
  guest 0x14, or F_0033DD34 under it); only with the Mii archive present (5 of 6 runs crashed; 2
  without it clean), with or without widescreen and the camera aspect patch; never on the probe
  (same Mii database, same route). Not solved: the archive stays out (user's SD and the zip). A
  guard at 0x2B68B0 stops the list walk at a node outside game memory (logged).
- Widescreen and the bottom screen: the game draws the bottom screen into the same 240x400 target
  with a 320-wide viewport; those draws are now left alone (the viewport squeeze for partial
  viewports had distorted them: no file select or pause detection, blue bars). Draws into part of
  the top screen (the map's item box Mushroom, its own camera) are squeezed by their viewport and
  scissor toward the screen's centre; the main cameras by the aspect patch; 2D in the shader.
- Pointer: a right stick click shows or hides it (single screen); the stick alone never brings it up
  (the user saw the bottom screen with the pointer at course starts). After a scene change the first
  new bottom picture decides whether the file select or a dialog is gone (dropping it at the scene
  change itself flickered at the title screen).
- Single screen: a scene change now ends the file select or dialog view at once (no new bottom
  pictures arrive while the next scene loads), and in a course (HUD on the bottom screen) the right
  stick no longer brings the pointer up (a nudge covered the course for 3 s; the user saw the bottom
  screen at a course start). Console run158.
- Miis: the game uses them for StreetPass (received Miis, the counter, Mystery Box gifts) and the
  file's owner Mii; drawing one needs the system's CFL_Res.dat (Mii Data title 0004009B00010202),
  which the port loads when the user supplies it (README). Nothing built in.

## 2026-11-13 (night 2): widescreen, smooth edges, motion, rumble, HOME

- Motion: the game asks for the accelerometer and gyroscope (hid 0x11/0x13, now in the receipt) and
  uses them (GyroLauncher, gyro camera, GuideGyro). Its hid library keeps pointers to the shared
  memory's sections at 0x1F39B8: pad 0, touch 0xA8, accelerometer 0x108, gyroscope 0x158, debug
  pad 0x238; samples are 6-byte x, y, z (s16). hid_update now writes both rings (8 and 32 entries
  from +0x20, the newest also at +0x18) from msr_gyro/msr_accel, which main_nx.c fills from the
  Switch motion sensor (handheld, Pro Controller, right Joy-Con; turns/s x 360 x 9.2 = the 3DS raw
  with the coefficient we report; g x 512). Port menu: off, on, on inverted. Untested in a motion
  section (sys-botbase cannot tilt).
- Widescreen (single-screen layout, port menu, on by default): draws into the top screen's 240x400
  target get the factor 15/16 in VertexState.base.x (dk_pica.c dkr_wide) and every vertex shader
  (vsgen.c, pica2glsl.py, pica_vsh.glsl) scales clip y (the screen's horizontal) by it, except an
  orthographic vertex at the screen's edge (|y| >= 0.999: full-screen quads, fades); the output
  stretches the 400-wide picture to 1280x720. Nothing else changes (images, copies, in-between
  frames). Pack's 8 vertex shaders rebuilt from their records. Console run148: full width, right
  proportions, more of the course at the sides, the title card full width.
- Smooth edges (port menu, on): FXAA (aa_fsh.glsl) instead of the copy of the top picture to the
  output (main_nx.c aa_draw; linear sampler, descriptor per swap slot). Console run149: edges
  visibly smoother; a faint line in 1-1's grass is in the game's picture without it too.
- Rumble (port menu, on): the game's sound effects by name (F_002710B8, pre-patch) set a rumble
  (hle_hid_gsp.c msr_se_played): damage, a life lost, hip drop landing, explosions, breaking,
  stomps, kicked shells; only while a button or stick was used in the last 5 s (the title demos
  make the same sounds). Probe: the title demo's kicks, breaks, stomps and damage matched.
- HOME menu mid-course (console run150): the game is suspended while away (process suspension of
  an application), back at 60 with sound, the pause menu works after. Sleep goes the same way;
  not testable remotely.
- Bosses: past what a scripted walk reaches (the P-Wing skips them); left to playing.

## 2026-11-13 (afternoon): every world, World 2-2's 30 fps

- Test option world_swap.txt (Switch, in the game folder) / MSR_WORLD_SWAP (probe): World 1's
  courses swapped with world N's (2-17; 9 is the final castle's, 10-17 the special worlds) in the
  course table, GameSystemDataTable.szs -> CourseList.byml ({Worlds: [{Course: [{Type, Stage,
  Scenario, Miniature, CollectCoinNum}]}]}). F_0016A114 copies what it needs from the table once,
  right after fetching it, so the swap runs there (pre-patch 0x16A170) and swaps the values inside
  each course entry (file_cache.c msr_world_swap). With a save that has World 1 open, the 1-1 and
  1-2 slots then load world N's first two courses. Never in a release: the file only exists while
  a test runs (ws.sh in the session scratch).
- Console, worlds 2-8 and S1-S3 (runs 098-115, the user's save restored after each): every course
  loads and plays, no errors; 2-1 castle, 2-2 dungeon, 3-1 desert, 3-2, 4-1, Mystery Box, 5-1,
  6-1, 6-2 pyramid, 7, 8 and the special worlds; 80+ fragment shaders new to the pack compiled.
- World 2-2 (CavePatanStage) at 60: its in-between frames were left out almost every frame (about
  150 a 5 s). Probe dumps (MSR_INTERP_CUT=n or -1 with MSR_INTERP_AFTER=frame: every draw of one
  frame, its partner and the constants that differ) showed two things. (1) The level's shaders
  read constants by address register, and c62/c63 still held the last frame's firefly positions
  from the previous frame's last draws: the distance now only counts constants the shader can
  read (interp.c vs_used, from its entry point; from the base up when indexed) that both frames
  wrote in the window before the draw (pica_cmd.c pica_vs_written). Probe: 11 -> 105 in-between
  frames in 2-2. (2) The particle batches (stride-9 per-instance constants: c8/c9, c17/c18, ...)
  come in another order each frame and never pair. Such 'too different' draws are now drawn as in
  B and still count as present: a frame is left out when draws with no same-signature partner
  dominate or under a fifth blend (a camera cut makes every pair far, nothing blends: B's picture).
  Probe: in-between pictures in 2-2 look right; console run142: 2-2 147-148 of 150 shown per 5 s,
  0-2 left out (was ~150 left out); 2-1 as before.
- Castles: "N a b" form of world_swap.txt (World 1's two open slots take world N's slots a, b).
  Console runs 125-141: the final world's lava course and last castle ("9 3 7", with its opening
  scene), and every castle or airship of Worlds 2-8 and S1-S8 ("N 1 7"): all load and play, no
  errors. The boss rooms at their ends are past what a scripted walk reaches.
- GPU profile (gpu_profile.txt: the second to start at; 20000 draws each timed alone, the costliest
  fragment configurations and targets in the receipt). World 5-1 at 3x: one lit configuration
  (E19B24929ECC84DF, 3 textures, fragment lighting) 31% of draw time, 1.35 ms a draw. HD textures'
  anisotropic filtering is not it (gpu_aniso.txt 1x: 1.33 ms). Its shader is ~470 Maxwell
  instructions, many of them unpacking register words per pixel: the combiner constants, buffer
  colour, ambient, alpha reference and every light's colours, position, spot direction and distance
  bias/scale. Those are now unpacked once per draw (dk_pica.c fs_fill; pica_fsh.glsl FragmentState
  tevc/bufcol/amb/lt; uniform block 0xA00): host uam, 3776 -> 2432 bytes for that shader, the other
  lit ones alike. Console: 1.35 -> 1.01 ms a draw, 20000 draws 1227 -> 1032 ms, 5-1 draw time per
  5 s ~2540 -> ~2250 ms. The Switch's own cache moved to shadercache2 (old shaders would read the
  old block). Pack rebuilt on the PC (tools/shaders/mkpack_records.sh) from 465 records (Switch run
  folders' fs_new.bin and 7 probe runs through World 1's slots with MSR_FS_DUMP): 930 fragment + 8
  vertex shaders; the 68 configurations seen only on the console before are compiled there once.
- Resolution drops in play: about one per two minutes across 69 runs; several fell on shader
  compiles on the Switch (now in the pack), the rest at 66-69% GPU busy.
- 3D mode guide (GuideView3D, two "3D" buttons at the top screen's bottom left at course starts,
  greyed with the slider down): its appear function F_0012CC84 returns at once (pre-patch; with
  SYNC_OUT: a wrapper tail-calls it after restoring sp, and without it the first try lost control
  on the pause menu, console run145). Console run146: no guide, pause, Return to course selection?,
  Cancel, resume.
- HD pack title logo: the pack's logo textures carry no "HD" mark.
- Load log: only half seconds with 4 or more reads.
- File select "New Game" fixed. The file buttons' state byte (+0xC: 0 NewWait, 1 PlayWait, 4
  CopyWait; F_00264954) comes from "is this file new" (F_00264D18 = not F_0026B48C(record +0x20)):
  the file's owner Mii, a 0x60-byte block (Mii store data size) read from the save by F_0014E9B8.
  Without the system Mii data the premade Mii a new file gets is all zero, so every saved file
  looked new: labelled "New Game" and created again when picked (new date, "The file has been
  created"). Pre-patch 0x264D18: a file with a Mii or a creation date (record +0x28, set when the
  game creates a file, saved) is not new. Probe (user's save): A "WORLD 1" with the info icon, B and
  C "New Game"; console run121: the same, and A goes straight to the World map.
- Shader pack from the console's cache after the world tests: 456 shaders (was 260).

## 2026-11-13 (night)

- Shader pack: the builds had none, so every shader was compiled on the console the first time it
  was needed: 159 compiles in the logs, 574 ms each on average (median 546, longest 4505), the draws
  that need one skipped meanwhile. The console's shadercache (252 fragment, 8 vertex) made with
  mkpack.py into build/nx/shaders.pack (1.1 MB) and linked in. Console run089 (World 1 route): pack
  of 260 loaded, 0 draws on the general shader, 0 waited for a compile, 0 vertex draws on the
  interpreter.
- Load log (main_nx.c load_watch, receipt lines "load:"): scene changes and every half second with
  file reads. Run089: boot 100% busy for 1.5 s; entering 1-1 from the map: 3.2 MB read in under
  60 ms, game threads 45-60% busy (as in play), 29-30 pictures a second throughout. Loading time is
  the game's own fades and title card; a native decompressor would not shorten it.
- Single-screen mode for SM3DL (main_nx.c): MSR-nx's Metroid detectors replaced by bottom_kind()
  (course HUD, pause menu, file select, dialogs), checked on 4000 probe bottom pictures and the
  console's. Course HUD: the bar (rows 0-34) at 1.5x top centre, the item box ring (86,54 148x148)
  cut round under the timer (hud_fsh.glsl modes). File select and dialogs, and the pause menu, show
  the bottom screen by themselves. Pointer: right stick (360 px/s at full tilt, time-based; input is
  read more often than once a refresh) brings the bottom screen up, ZL touches, gone 3 s after the
  last use. Console runs 091-095: file select, "file created", map, pointer, HUD in 1-1, pause,
  ZL on "To Course Selection" -> "Return to course selection?", B back, resumed.
- Bottom screen (for a single-screen mode): title "Press A", file select, World map (world tabs,
  course info), in a course the course name, star medals, lives, item box and two arrow buttons,
  the pause menu's options. With the top-only layout the pause options are unseen.

## 2026-11-13 (day, 2): World 1 castle, the clock, Item box button

- World 1 castle (console, the user's save, map -> castle): "The software was closed because an
  error occurred", also with the build from before today. The port's stall check had stopped it:
  the file loader (queue 154F0FBC, receive loop at 0x10B9DC) drains ~250 surplus counts of its
  light semaphore, each pass unlocking its mutex with the same ArbitrateAddress signal, and the
  check stops the game after 200 identical calls in a row. Signals never wait, so they now get an
  allowance of 200,000 (os/svc.c). Probe (console save, castle) and console: the castle loads and
  plays; cleared with the P-Wing, "Save complete!", the castle shown cleared on the map.
- Clock: the shared page's date block had 0xFFFFFFFF at +0x10, which nn::fnd::DateTime::GetNow
  (0x1077B8) divides by as the tick rate (a 3DS has 268,111,856), and it was first written at the
  first VBlank, after the game read it at boot (its base came out -100 years). Every date the game
  made was wrong: file creation dates (record +0x28, Unix seconds, F_002912F4 -> F_0028CE10) such as
  2054-08-02 and 2049-10-13 on the console. On the probe the user's save even started over as a new
  game (the opening story, W1 start, 4 lives) when picked; with the fix it loads (Tanooki, 54 coins,
  the map). Now the block is written before the game starts, with the 3DS tick rate, and on the
  Switch with the console's local time (main_nx.c msr_nx_local_ms1900). Console: a clear dates the
  file 2026-11-12 23:35 (the console's clock).
- The file select still labels the saved file "New Game" on every start, also with a correct date,
  so it is not the date. Creating the file in memory changes only the date (record +0x28 at
  0x16642E4C and the copy at 0x15DC67C0), yet the label then shows WORLD 1; save header +0xC is 1 in
  the user's save and 4 after a save on the console. The record is read by the loader at
  F_00264204 (field by field); the label code is still to be found.
- File cache: F_001C4F04 (wait for every request below the count) waited forever on an emptied
  slot; it now skips them (0x1C4F40). It is the array's fourth and last user.
- Item box button: the Metroid "Next beam" binding is "Item box" (ZR by default): a tap on the item
  box at (160, 125), so the stocked item can be used docked or with the bottom screen hidden
  (sys-botbase taps do not reach the game, the console being docked). Console: ZR in the castle
  offered the P-Wing.

## 2026-11-13 (day): item box Mushroom fixed; resident files read once

Two causes, both in how scenes hand over memory (runtime/os/file_cache.c, pre-patches in
tools/gen/generate.py):
- Files read twice. The game keeps every file it reads in one request array (F_00109264 looks a
  name up there first; requests 0xBC bytes: +8 name, +0x50 state 3 = loaded, +0x94 heap, +0xB8
  the archive). After a file is picked, the "second resident" step (F_00154DB0 state 2, the list
  resource 第二常駐 loaded by F_001CAFDC, current heap set to the resident heap) reads ~67 archives
  into the resident heap through that array, but every scene change empties the whole array
  (F_001E26B4 / F_001E3150 -> F_001BB8FC -> F_001C4EA0), so the map and the first course read them
  again (55 duplicate reads on the probe route; the 3.3 MB resident heap ran out). The clear now
  keeps requests whose heap is the resident heap (noted from the second-resident step's requests)
  and new requests (F_00289C50) reuse emptied slots. If the resident heap is emptied or destroyed
  (its vtable's 0x2F3104 / 0x2F30B0) the kept requests are dropped. Probe: 3 duplicate reads left
  (title demo files and the course map, scene heap), 3.3 MB enough on the route (8 MB kept).
- Earlier notes said the list job F_001DA2DC was the preload: it is the ambient sound source
  factory (F_00334834 makes sound sources by Shift-JIS name); the guest stack walk had picked a
  stale return address.
- The item box model's vertices overwritten. Models are set up with a memory area (F_0027264C:
  FCRAM 0x10000, VRAM-A 0x20000, VRAM-B 0x30000, chosen by free VRAM). VRAM is a frame allocator
  (object +0x18/+0x1C current A/B, +0x20/+0x24 ends) rewound at every scene change to a mark saved
  when the scene starts (F_001C0ED4 saves, F_0024F208 -> F_0024F2BC rewinds; mark 0x1F172D1C on
  this route). The item box Mushroom, a resident model set up during the World map, got VRAM after
  the mark (0x1F265E80 / 0x1F2661B0) and the first course's uploads overwrote it (DMA 1662FD80 ->
  1F25F100). Models whose heap is the resident heap now keep their buffers in FCRAM (0x2727C4).
  Found by a gdb watchpoint on the model's VRAM pointer (written by F_002A9FE4, nw resource setup
  with an allocator) and one on the allocator's cursor.
- Probe: the bottom screen's 268-triangle item model drew 429,858 fragments (positions near 1e33);
  now 6,359, the Mushroom drawn right, also after To Course Selection and back, and after Quit to
  the title, the file select and the course again (runs ib36-ib39).
- Console (run078/079, test profile, the user's save and settings restored and checked after):
  World map and 1-1 at 60 fps, the Mushroom right in the item box in 1-1, after the pause menu's
  To Course Selection and in 1-1 again.
- Probe tracing added: MSR_RESLOG now also logs the file cache (lookups, requests, clears, scene
  ends, the resident step's states); MSR_DMA_STACK logs the guest stack of VRAM uploads;
  MSR_DRAWVS logs a draw's vertex array addresses.

## 2026-11-13 (night, 4): file select "New Game", preload lists

- Every start, the file select labels file A "New Game" and, when it is picked, says "The file has
  been created", while the file's progress loads (map position, coins, power-up, stocked item,
  lives: record +4/+6/+7/+0x3E unchanged; probe runs sv3/sv5). Creating it again changes only
  record +0x28 (0x5DA26666 in the user's save from before the Mii skip, then "cpv2"); with "cpv2"
  saved, the next start still shows "New Game", so that field is not what the label reads.
- The save's blocks from 0x18 (copied from a sub-object at 0x16640288: +0 8-byte time, +8 0x180,
  +0x188 0x500; then 96 records of 0x60 and 96 u16 at 0x16640944 / 0x16642D54, managed around
  F_00327C9C by name) are zero in memory at every point seen, also in the user's save after 1-2 was
  reached. Whether course clears and star medals live there (and so are lost) needs a course
  cleared on the console; not settled.
- Preload: F_001DCBDC formats "PreLoadFileList%d" (0x3B85CC) for 3 lists, checks the file exists
  (F_002907D8 -> F_001061BC), gets a holder for it (F_00243258) and, for list 0, starts the list
  job (F_002905E8 / F_001BB950). This is the first batch of the double load above.

## 2026-11-13 (night, 3): flat dispatch table, soak, busy time

- cpu/dispatch.c: indirect calls and jumps look their target up in a flat table (one u32 per
  halfword of code, entry index + 1; 5.5 MB, built in a constructor) instead of a binary search
  over 17,173 entries (TriAevum-Switch's change). Probe: 60 s route, no fatal. Console, same route
  (runs 073 flat / 074 search), game threads busy per 5 s: 1980/2062, 1997/2124, 1742/1842,
  1456/1556, 2578/2749, 2300/2557 ms (3-10% less).
- New report line "game threads busy": the period less the time the scheduler slept with every
  game thread waiting (os/sched.c msr_sched_idle_ns).
- Soak (run072): 10 minutes of the title demos at 3x, 60 fps, HD textures: 29.6-30.1 game frames
  a second throughout, no error; the demos (1-1, the trick room, the castle wall) drawn right.

## 2026-11-13 (night, 2): resident files loaded twice, narrowed down (not fixed)

Probe tracing (MSR_RESLOG=1; pre-patches in tools/gen/generate.py call msr_dbg_res in
os/hle_hid_gsp.c): archive loads (F_002DDD10), resource searches (F_00290690) and misses,
registrations (F_00290B10, with the caller), load jobs (F_001BF658, guest stack).
- Resource holders: a manager (0x1559B22C here) keeps a ring of holders ([+0] array, [+4] size,
  [+8] start, [+12] count); each holder's +0x90 is a binary tree (node: +4 left/smaller, +8 right,
  +0x10 entry {vtbl 3D9C3C, char* name, resource, heap, name chars}); F_00290690 walks every
  holder (signed byte compare; checked, correct). F_00243274 = find, else pick a holder
  (F_0024BC5C reads a BYML list, F_0029111C) and register (F_00290B10), then load.
- After the file is picked, ONE list job (F_001DA2DC via F_00334834 at 0x334884) loads ~73
  resident archives (AssistItem ... WindowMessage, KinokoSuper among them) into the resident heap
  0x140241DC but registers none of them (no F_00290B10 call for any). The World map then finds
  nothing (the resident holder 0x14024254 is empty at that moment), registers each into it
  (from 0x27E348 / 0x241800) and loads it again: the 52-entry tree seen later is the second copy.
  This is the 3.3 MB heap overflow (stopgap PATCHES 0x101D48: 8 MB) and, most likely, the item box
  glitch: the second copy is loaded during the map scene, so its VRAM is presumably the scene's and
  is reused by the next scene's DMA (16AE3100 -> 1F25F100 over the mushroom's 1F2661B0).
- Not found yet: what is meant to take the list job's loaded files (the list object, 0x68 bytes,
  vtable 3D76D8, made in F_001DA2DC; F_002B9B3C sets its +0x54 flag at creation) and register them.
  gdb runs change the game's timing (under gdb a run once cleared the holder), so the tracing is
  built into the probe instead.

## 2026-11-13 (night): HD texture packs

- The user's pack (HenrikoMagnifico, SM3DL 4K 1.2.0b 1080p; 298 PNGs for 0004000000054000, pack.json
  use_new_hash, flip_png_files) names textures by two CityHash64 schemes: Citra's original, of the
  texture's bytes as in memory (w*h*bits/8), and the newer one, of the texels decoded to RGBA8 in
  memory row order. Found by pairing pack images with probe-dumped textures (MSR_TEXDUMP) by
  appearance and trying hash variants (xxh3/xxh64/CityHash64 over raw, untiled, decoded data).
  The port uses the original hash (no decoding needed); packs carry both names.
- tools/texpack.py: flips to the port's row order (image row 0 = the texture's last memory row),
  caps the size (--max, default 1024), mipmaps, BC1 (opaque) or BC3, numpy encoder (PCA endpoints,
  34-37 dB), dedupes identical images; 297 names, 282 images, 72 MB.
- gpu/texpack.c: CityHash64 in C (checked: the probe's lookups give the same hits as Python), the
  index, lookup by hash + original size. dk_pica.c: a texture's replacement is looked up when its
  bytes change (both the VRAM and the CPU texture paths), loaded on first use into a 256 MB block
  with every mip level (copy engine from an 8 MB staging block), sampled trilinear with 4x
  anisotropy. Port menu "HD textures" (settings.ini hd=1), on when the .pak is there.
- Loading: reading each replacement from the SD card took 30-36 ms (34 at the title: 1.24 s, felt as
  hitches). Now the whole .pak is read once, on its own thread at start (72 MB in 2.4 s), into a
  GPU-visible block, and a replacement is only copy-engine work from it (36 loads in 0.1 ms);
  until the read is done textures keep their originals.
- Probe (title, file select, map, 1-1): 70 of 254 distinct textures replaced. Console (run068): 34
  loaded at the title, 99 textures replaced by the end of 1-1, GPU time in 1-1 at 3x as before
  (1244-1290 ms of draws per 5 s); the pictures are right (no flipped or garbled textures).

## 2026-11-12 (evening): cheats

- Port menu rows (settings.ini cheat_lives, cheat_coins, cheat_jump, cheat_item), applied once per
  refresh by port_menu.c port_menu_cheats_apply:
  - the player record: [0x3E23C4] +0x14 +0x1C +0x90 +0x1B0, then +0x20 = game data (records at
    +4, current index at +8, 0x60 bytes each; F_002913C4 + F_0025BB48). Record +0x04 coins (u8;
    0x138BA0 wraps 99 -> 0 with a 1-up), +0x06 power-up, +0x07 stocked item (0x251988 writes it),
    +0x3E lives (s16, cap 1110; 0x138C38 / 0x138C7C);
  - the same object's +0x24 = the course's live copy (F_0025BB58): +0 coins, +4 power-up, +8 item,
    +0x18 timer (frames). The community AR "Lower Slot" code writes its +8.
  - every pointer is checked to lie in the heap before it is followed.
- Moon jump speeds: Gentle 3.0, Strong 32.0 (msr_cheat_moonjump holds the float bits). On the
  probe 8 and 14 still left the view within 2 s of holding B; at 3.0 Mario climbs in view and lands
  again after B is let go (also seen on the console).
- Moon jump: PRE_PATCHES at 0x258EA4 (the stm of Mario's velocity): y = 32.0 while B is held and
  msr_cheat_moonjump is set, as the AR "Jump in Mid-Air" code (USA list, jvhellraiser/
  CTRPF-AR-CHEAT-CODES). The AR addresses themselves do not apply: the heap layout differs.
- Console (test profile, save restored after): coins 99 and lives 99 on the HUD, Mario rises while B
  is held, the item box starts 1-2 with a Fire Flower and drops it when touched; the box refills at
  the next level, not at once (its display is set up when a level starts, 0x183DC0 -> 0x257D88).
  Also seen: the map showed W1-2, so finishing 1-1 is kept in the save. The Mushroom in the box
  is the model the item box glitch breaks; the Fire Flower was drawn right.
- Probe tools: MSR_MEMDUMP="t,..." (data/bss from 0x3E1000 up to the first unmapped page, then the
  64 MB heap: the heap starts at file size - 64 MB), MSR_POKE="t:addr:value:size,...",
  MSR_MOONJUMP=1.

## 2026-11-12 (afternoon): StreetPass box, save notes

- The Welcome / StreetPass dialogs at every start: the game opens its StreetPass box (cecd:u Open,
  MBoxInfo) at boot; with none it runs the first-start dialogs. Activate then failed in three ways:
  - archive 3 (SelfNCCH) path type 2 = ExeFS file "icon" (the SMDH) was not served: now from
    <extract>/icon.bin (tools/extract_3ds.py writes it);
  - no cecd service: os/hle_cecd.c keeps the box as files in save_cec/ (Open, Read, Write, the
    message calls, Delete, SetData, ReadData, OpenAndRead/Write, state and event handles);
  - what the console's cecd adds: ReadData answers (1: agreement version 7F7F, 2: accepted, 3: no
    parental limit, as Citra), the box list header "hh" v1 and its box names, box info "bb" with
    its own size, an empty outbox index "gg" made with the outbox.
  Probe and console: "StreetPass has been activated", then a one-time "turn wireless
  communication on" note; the next start goes straight to the title screen. The console's
  save_cec/ was kept (the user wanted the dialogs gone).
- Save check, not settled: a file created and left during the opening is not kept (the save the
  game writes then has only the header and 4 bytes at 0x2BF0 changed; the serializer F_00327D80
  copies the game's in-memory records, 0x180 + 0x500 + 0x2400 + 0xC0 bytes from 0x18, then per-file
  records from 0x2B78). A course clear could not be scripted on the probe (the World map ignored
  the scripted stick), so whether a finished course is kept needs a test on the console.
  Probe runs must copy save/ and save_ext7/ (ubll.lst) and save_cec/ together.
- Probe tools: MSR_FSWRITE_STACK (stack of every file write), MSR_TRACE_CALLFROM=<lr> (targets
  of indirect calls returning there).

## 2026-11-12 (day): automatic resolution

- Port menu row "Lower it when the GPU is busy" (settings.ini drs=1, on by default). main_nx.c
  drs_tick, every 0.5 s: GPU busy share = the game's draws and VRAM work (dk_pica.c dkr_busy_ns,
  from the GPU timestamps; in-between frames included) over wall time. Down half a step (3x, 2.5x,
  2x, 1.5x) over 80%, or over 65% with 2+ pictures late; up when busy x the next size's pixel
  ratio stays under 65%, not sooner than 3 s after a change; a step up undone within 5 s doubles
  that wait (up to 60 s). Never above the menu's size. The change is taken between frames
  (hle_hid_gsp.c msr_frame_boundary_hook after the top-left transfer and its in-between frame).
- sdmc:/switch/sm3dl/drs_test "down late up" sets other thresholds, for testing.
- Console (runs 060-061, thresholds 0.28/0.25/0.22 to force it in 1-1): 3x -> 2.5x -> 2x -> 1.5x and
  back up at a death's reload, then down again with the longer wait; pictures right at every
  size. A change costs 5-20 ms on the game thread (render targets read back and made again).
  With the real thresholds 1-1 stays at 3x (busy about 30%).

## 2026-11-12 (morning): 2.5x resolution, render target compression

Ideas from TriAevum-Switch's port notes (GPL-3, read only; no code taken).
- Port menu: 3D screen resolution 2.5x (1000 x 600), between 2x and 3x. settings.ini keeps its old
  indexes (0-3); 2.5x is index 4. The renderer already took any number of half steps. The start-up
  scaler self-test now also runs at 2.5x.
- deko3d hardware compression (DkImageFlags_HwCompression) on colour and depth render targets.
  Depth is only ever drawn into and fully cleared; colour is read by the compute kernels through
  texelFetch and by the copy engine, both compression-aware. K_LOAD (VRAM -> target), the one
  imageStore into a target, now writes a scratch image (g_ld_mem, 8 MB) that dkCmdBufCopyImage
  copies in. Off with sdmc:/switch/sm3dl/no_compress (or MSR_NO_COMPRESS). Log line
  "gpu: render target compression on|off".
- Console, World 1-1, same scripted route each run (runs 057-059), per 5 s in the course:
  | | GPU draws | VRAM work | late pictures |
  |---|---|---|---|
  | 3x, compression off | 1347-1359 ms | 334-345 ms | 1-6 |
  | 3x, compression on | 1208-1223 ms | 305-313 ms | 2-7 |
  | 2.5x, compression on | 965-980 ms | 266-272 ms | 2-7 |
  Heaviest window: 2387 / 2284 / 1816 ms of draws. Pictures looked right in all three.
- The 2.5x self-test first failed: it read images back through the 2 MB read-back buffer, and a
  2.5x test image is 2.4 MB (exactly 2 MB matched). RB_SIZE is now 8 MB; all four 2.5x checks pass.
  The game itself never reads scaled images through it.

## 2026-11-12 (night): 60 pictures a second, Mii notice, layout shortcut

- Mii notice: the game opens NotCreatedMyMii on every start when the Mii library finds no personal
  Mii (file select state at 0x35CBC0: 0x32600C < 0 stores the dialog made at 0x14BCD4 and goes to the
  dialog state). Pre-patch at 0x35CC3C: straight to the state the game enters after OK ([0x35CC80]).
  Found with a temporary watch on the dialog object (functions entered with it in r0/r1). Probe: file
  creation goes straight to World 1-1.
- Frame limiter: MSR_WAITHIST (probe) counts waits and sleeps with the game's call stack; the main
  thread polls with 10 ms sleeps in F_001CEE48 until [this+0x5C] = 2 VBlanks have passed. At 1 the
  game runs at double speed (the attract demo moved on twice as fast): its world steps per frame
  (8 constants of 1/30 s in the whole program), so true 60 would mean changing every step.
- In-between frames (gpu/interp.c): each window (GX commands after the bottom screen's or right
  eye's transfer up to the top-left transfer) keeps every draw's float uniforms and a signature;
  right after the top-left transfer the window runs again from its saved PICA state with each
  matched draw's uniforms halfway between the two frames, uploads skipped, writes outside VRAM
  skipped, and the final transfer into a GPU slot of its own (dk_pica.c INTERP_FB) that main_nx.c
  shows for one refresh before the new picture. Rules found on the probe: draws without depth test
  (the 2D interface: the timer's digit is a texture offset, blended it showed half of two digits)
  and denormal floats (integers kept as bit patterns: a light's kind went 1 -> 1.4e-45) stay as in
  B; matching takes, among the next draws with the signature, the closest uniforms and none past 12%
  apart (3 new draws in the level intro wipe shifted repeated quads onto their neighbours and the
  wipe vanished); under 60% matched (a scene change): no in-between picture. Probe, World 1-1 with
  the intro wipe: in-between pictures 0.95 off the nearest real one on average, real ones 5.5 apart;
  replayed with blending off they equal the real ones exactly.
- Switch cost: the replay first took 8 ms of the game thread a frame (34 us a draw); the renderer
  now keeps each live draw's vertex, index, program and descriptor data and shaders by its index in
  the window, and the replay uses them (7.5 us a draw, 3.8 ms a frame). Drawing it in the game's
  idle time instead does not work in SM3DL: it submits a frame right after a VBlank and computes the
  next one meanwhile, so the idle time comes after the picture is shown (most were dropped).
  The screen output got its own high-priority queue, waiting on the renderer's fence at the last
  latch (present_shared.txt puts it back on the shared queue): late pictures at 3x in 1-1 fell from
  30-90 to 3-54 a 5 s.
- Results (Switch, 1-1 with deaths): at 2x 290-297 different pictures shown a 5 s, 1-7 more than
  22 ms apart; game speed the same as with 60 off (its own dips at deaths and loads are in both).
  At 3x the GPU draws about 3.4-4.0 s a 5 s in busy parts; the game keeps 30, pacing slips there.
- Frame counter: different top-screen pictures shown (60 with in-between frames). Right stick click:
  next screen layout (on release; not with the left stick, the screenshot; not when mapped).
- The console's applet manager (0100000000000023, 2001-0105) crashed during a title takeover
  launch after many test launches in a row, before the NRO was sent; needs a restart by hand.

## 2026-11-11 (evening): first hands-on test, pacing, 3x, item box diagnosis

- The user's test (handheld, 2x, frame rate option at 30): runs well, smoother with the option at 60,
  2x showed no cost, menu still titled MSR-nx, item box mushroom drawn broken in 1-2.
- SM3DL draws 30 pictures a second and shows each for two VBlanks (probe MSR_SWAPLOG: the top
  framebuffer changes every other latch, header 0x101 then 0x100). The speed meter counted latches
  (60); it now gives new pictures and refreshes ("29.9 (60.0 refreshes)"), the on-screen counter
  new pictures. MSR-nx's frame rate option only changed how often the main loop looked (4 or
  16.7 ms); it is gone: the loop now wakes when a VBlank latches a picture (msr_shown_hook).
- Pacing: VBlanks reached the game 16.71 ms apart with no spread, but the pictures as presented had
  about 45 in 300 more than 22 ms apart: the 3DS's 59.83 Hz against the display's 60 Hz drifted, and
  every few seconds the pictures fell on the display's refresh. VBlank lock: our own vi window
  (main_nx.c replaces libnx's default_window.c: __nx_win_init/exit, nwindowGetDefault) gives the
  display's vsync event; a thread notes each refresh and gsp_vblank moves the VBlank timer toward
  3 ms after it (an eighth of the error a VBlank; sched_timer_tune). In 1-1: 0 to 2 pictures in 300
  over 22 ms (was 30 to 48), phase error 0.03 ms. vsync_lock_off.txt turns it off.
- Resolution: 3x added (scale=3; shadow slots 12 MB, large pictures 16 MB). The scaler drew at the
  larger size but never showed it: SM3DL's framebuffers are outside VRAM (slots) and hires_capture
  only ran for VRAM ones; and a large picture was dropped when the next framebuffer was written
  (hires_written assumed 3 bytes a pixel; SM3DL's are RGB565). Now 297 of 297 shown large at 3x,
  30 pictures a second, GPU draws 2.25 s per 5 s.
- Port menu: titled SM3DL-nx.
- Item box: with an item stocked the bottom screen's 3D item (268 triangles, lit) is drawn with
  vertex positions near 1e33, on the probe's reference renderer too (MSR_DRAWVS, MSR_TRACEDRAW):
  its vertex buffer in VRAM (0x1F2661B0, uploaded by DMA from 0x14279F24 in the resident heap) is
  overwritten by a later DMA (16AE3100 -> 1F25F100, 0xAA80 bytes) when the next scene loads, while
  the item box still draws from it. Likely the same root as the duplicate resident loads: the item
  box ends up with a copy whose VRAM the scene frees. Next: that root cause.

## 2026-11-11 (morning, 3): sound confirmed

- Sound recording: record_sound.txt (seconds) in the game folder records what goes to audout into
  the run folder as sound.wav (rig/sound_test.sh). 150 s through the opening, the World 1 map and
  1-1: no clicks, mixed at real time; listened to and confirmed good.
- Dekopon (GPL-2 Azahar fork, read for ideas only): async shader compiles and audio buffering we
  already have; to try: pinning the game, present and audio threads to their own cores, a higher
  audio thread priority, sleep-then-spin frame pacing, CPU boost while loading.
- Thread layout: by default the game threads and the audio thread both ran on core 1. Now main on
  core 0, game threads on core 1, audio on core 2 at priority 0x28 (ahead of the shader compiler);
  threads_default.txt in the game folder restores the old layout. play2.sh both ways: same
  pictures per second (59.0 vs 57.6 average, the difference is the last sample at the quit) with
  the same dips at the same moments (56.7, 57.1, 52.5: loads), so no speed gain; kept so the sound
  never waits behind the game. CPU boost while loading: the CPU already runs at 1785 MHz.
- Load dips: every dip lines up with a scene's loader thread. File reads (now in the 5 s report)
  block every game thread: 206 reads, 3.4 MB in 233 ms entering 1-1 (about 1 ms per seek and
  read on the SD card). RomFS chunk cache (hle_fs_cfg.c romfs_read, 256 KB chunks, up to
  128 MB): probe with MSR_RCCHECK, every cached read equal to a direct one; Switch play2.sh: read
  time 1,230 -> 774 ms per run, entering 1-1 233 -> 71 ms, dips 52.3 -> 54.5, 56.7 -> 57.3,
  57.2 -> 57.8; 38 MB cached. The rest of each dip is the game's own work on the loader thread
  (it keeps the baton until its next kernel call; the 3DS would preempt it).

## 2026-11-11 (morning, 2): sound at real time, 60 in the water section

- Sound on the console: the 5 s report now gives the mix level (RMS and peak of the last 0.5 s):
  music and effects at RMS 1,300 to 7,400 in World 1. But only about 750 DSP frames were mixed
  per 5 s in a course (1,022 is real time): timers fire at kernel calls and a late timer dropped its
  missed periods. The DSP timer now makes up to 16 missed frames (sched_add_timer_catchup):
  1,002 to 1,043 per 5 s throughout. VBlank still drops.
- World 1-1's water section ran at 27 pictures per second: the game draws and transfers the top
  screen's right-eye image every frame (3 transfers a frame: 14CB69F0-style left, 14DB3D70-style
  right, bottom) even with the 3D slider at 0, and the right-eye framebuffers, never shown, still
  went the CPU way (one GPU wait of about 8 ms a frame). Right-eye framebuffers get GPU copies too
  (12 slots): 59.8 there, transfers 4 ms per 5 s. Next possible saving: not drawing the right eye.
- Right eye not drawn: after the left-eye transfer, when the previous frame's next transfer
  went to a right-eye framebuffer, draws and fills are skipped up to that transfer, which is
  skipped too (hle_hid_gsp.c eye_transfer, pica_cmd.c msr_eye_skip). Probe, 200 s with the same
  input, skip on and off: 798 of 798 saved frames identical, display transfers 17,947 -> 11,969.
  Switch, water section: draws 61k -> 33k per 5 s, GPU draw time 2.26 s -> 1.19 s, 0 order changes.

- Run folders are numbered after the highest existing one (the lowest free number reused deleted
  ones, and the rig fetched stale receipts); the receipt names SM3DL-nx.

## 2026-11-11 (morning): clean quit, correct pictures, full speed in World 1-1

- Quit (L + R + plus + minus) crashed: exit(0) left the audio thread and the game threads in the
  process to wake into the unloaded NRO (crash report: instruction abort after a wait). Now the game
  holds at its next switch (sched_parked), audio stops and its thread is joined, sched_shutdown()
  ends every game thread at its wait, then exit(0): back in hbmenu, no crash report.
- Pictures: now and then the top screen showed the bottom screen's picture plus a strip, or a
  course with the sky over most of it. Not GPU sync (Safe still showed it with copies from images);
  the frame plan (gpu/frame_plan.c, tuned on Metroid) skipped top-screen draws and the transfer
  copied what the shared render target last held. Frame plan off on the Switch: 28 of 28 course
  pictures correct with Safe, 14 of 14 with Fewer waits (kept as the default).
- Speed: SM3DL's six framebuffers are in FCRAM, so every display transfer went the CPU way (wait for
  the GPU, read back): GPU waits 1.5 s and transfers 0.7 s per 5 s, 26 pictures per second in 1-1.
  dk_pica.c now gives a framebuffer outside VRAM a slot after VRAM in the GPU buffer once it has
  been shown; transfers into it run on the GPU and the screen output reads the slot. 1-1: 58 to 59
  pictures per second, GPU waits 150 in 1.4 s, pictures correct.
- Duplicate resident loads, what is known (stopgap still in place): the 3.3 MB heap 0x140241DC
  (created by F_00105EBC from 0x101D5C) is never reset (watchpoint on its head). Boot preloads
  about 60 archives into it with the heap named in the request; scenes later request the same
  archives through F_001C21AC -> F_00334834 (object creation by type name) -> F_001DA288 (job
  factory) -> F_001BF658 (job), loaded on the loader thread by F_001BF704 -> F_00289C98 ->
  F_002DDD10. Ruled out: per-thread current heap (TLS slot lookup F_0028CF44 gives each thread
  its own object), heap reset. Next: what F_00334834's callers check before asking for an archive.

- Sound: the probe's mix (MSR_WAV) has music and effects at normal levels (RMS 1400 to 4000);
  not yet heard on the console.

## 2026-11-11 (night, 2): on the Switch, into World 1-1

- First Switch build: libuam built for the Switch (tools/switch/uam/build.sh skips a ccache
  launcher in meson's compile commands); sm3dl.nro 17 MB. rig/run_test.sh and rig/play_test.sh
  launch it through hbmenu (nxlink), drive it over sys-botbase and fetch the run's receipt.
- On the console: logo, first-run dialogs, file select, the storybook opening, the World 1 map
  and World 1-1 with Mario, rendered by deko3d; about 60 pictures per second at boot, 45 to 55 in
  1-1 with the GPU mostly idle.
- Rendering: 4 of the game's 8 vertex shader configurations have an early exit (JMPU at 107 to
  12E out of an IF block inside a subroutine); they ran on the GPU interpreter and drew wrongly
  (most of the sky and the title course missing). pica2glsl.py and vsgen.c now turn a forward jump
  out of an IF/JMP block into a flag that guards the rest of each enclosing block up to the
  target. Probe check: 745,710 draws, 4,474,260 vertices, 0 differ; vsgen_test: identical.
- Entering 1-1 ran the 3.3 MB resident heap (created at 0x101D5C) out of memory: the boot-time
  resident archives (ObjectData/SuperStar.szs, CoinCollect.szs, LayoutData/HeadPause.szs, ...)
  are loaded a second time into it when a scene asks for them (gdb on the loader F_002DDD10 and
  the heap allocator F_002F3194). Stopgap: PATCHES 0x101D48 makes the heap 8 MB. The lookup that
  should find the resident copies is still to be found.
- Probe: Break dumps the memory the registers point at; gdb recipes for allocation and load logs
  (tools in the scratch notes, not committed).
- Known: L + R + plus + minus quits with an error (a thread still running after unload); the Mii
  database is not created in shared extdata on the Switch.

## 2026-11-11 (night): first pictures on the PC probe

- Function finder: decode cache and targeted re-walks (6.5 min to 36 s); fixed two endless
  loops (dropped entries came back from the data rescan; a refused gap entry counted as added).
  Other-mode conflicts now drop the pointer-found Thumb side (the game is 99% ARM); the symmetric
  rule had dropped real ARM functions 0x2B061C and 0x178860. Pointed-to starts with a prologue
  are kept even inside another function. 17,173 functions.
- fs: archives 6 and 7 (extdata, shared extdata) are host folders next to the save folder; the
  game creates /ubll.lst and /CFL_DB.dat (Mii database) in shared extdata on first run.
- fs: archive 0x2345678A (another title's content) reads <extract>/sys_<title id>.romfs. The game
  loads CFL_Res.dat from the system Mii Data archive 0004009B00010202; without it the Mii setup
  parsed an unfilled buffer and crashed (watchpoint: F_0011379C converts a 20-entry table in
  place, source and destination overlapping). generate.py PRE_PATCHES: F_0010D298 returns 2 (its
  own "cannot") when sys_0004009B00010202.romfs is missing; the caller carries on without Miis.
- APT: GetAppletInfo and GetProgramId returned Metroid's title id. Library applets: a Request
  parameter is answered with a Response from the applet, StartLibraryApplet with WakeupByExit
  (applet closed). The game asks applet 0x406 after the StreetPass question.
- Probe pictures (reference renderer): the SUPER MARIO 3D LAND logo on the top screen and the
  first-run dialogs on the bottom screen (Welcome, StreetPass), advanced with A.
- Tools: tools/analyze/xref.py (literal, adr and pc-relative references to an address).

## 2026-11-10: fork, extraction, function discovery, translation, PC probe

- Dump: decrypted USA cartridge, title 0004000000054000, CTR-P-AREE. ExeFS code compressed.
  code.bin sha256 c705711154b1c514d7a0b5d133fabff42834110b198bd4cf86397d0d1c1597e9 (3,096,576 bytes),
  exheader.bin 01f86be6de4921dfda7aa74c390ab3243ba981482140bc8efb0c62fc51697b70,
  romfs.bin 5ff40bcfa56d5c0fe6cbfcfaf177aff983959ff987fb770843216fe2b7bb4159 (300,437,504 bytes).
- Layout: text 0x00100000 (2,758,524 bytes), rodata 0x003A2000 (257,616), data 0x003E1000
  (76,244), bss 251,524, stack 0x20000. No CRO modules. Services in the exheader include
  APT:U, fs:USER, gsp::Gpu, hid:USER, dsp::DSP, cfg:u, ptm:u, mic:u, ndm:u, boss, cecd, frd, ac.
- tools/extract_3ds.py: SM3DL hashes, also writes layout.json.
- tools/analyze/find_functions.py (new, MSR-nx used msr2ds's list): recursive descent from the
  entry, the constructor table (616 self-relative entries at 0x3A0DDC, called by a loop at
  0x3A0D9C), literal-pool and data pointers into text, pc-relative addresses (adr and
  `ldr rX, =k; add rX, pc, rX`), and prologues in uncovered gaps. Data-found entries inside
  code of the other mode are dropped; direct calls set a function's mode over pointer bit 0;
  Thumb candidates with Thumb-2-only instructions are rejected (the ARM11 is ARMv6K).
- Translator additions: ARMv6 SIMD and saturation (usat/ssat/usat16/ssat16, smlaXY/smulXY,
  smlad/smuad/smusd and X forms, qadd16/qsub16/qasx/qsax, sadd16/ssub16/sasx/ssax, uhadd8,
  uxtb16/uxtab16/sxtab/uxtab/uxtah, pkhtb, rev16, revsh). Q and GE flags not modelled: the game
  has no mrs, msr or sel. Old-style register calls (`mov lr, pc` or `add lr, pc, #k`, then
  `mov pc, rX`) are calls. Float library helper 0x3A0B68 returns to one of 4 slots after its call.
- Inherited bug fixed: thread calls on 0xFFFF8000 (current thread) failed; only 0xFFFF8001 was
  accepted (svc GetThreadPriority returned an error and the game called Break).
- Instruction tests against Unicorn: remaining differences are only the unmodelled Q/GE flags,
  addresses that wrap past 0xFFFFFFFF or sit at 0 (test artifacts), and Thumb-2 forms that are
  data.
- PC probe on Linux (tools/build_probe.sh, tools/pipeline.sh): whole game compiles in under
  3 minutes on 7 jobs. Runs reached: srv, 5 threads, APT wakeup, ndm, cfg, fs (RomFS opened,
  hundreds of reads), gsp (interrupt queue registered), mic, dsp.
