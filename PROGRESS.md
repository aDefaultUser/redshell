# RedShell progress

**The native player runs PAL Mario Kart Wii (`RMCP01`) and Retro Rewind 6.13.5
offline on Linux, from the opening through Grand Prix races, VS races, Battle
and Time Trials.**
It is a partial implementation. See the [README](README.md) for setup.

## Coverage

| Area | State |
|---|---|
| Opening and title | English widescreen opening, title screen and idle timeout in both editions |
| Licenses | License creation and selection screens. Nothing is read from or written to a save, and `--saved` picks a built-in existing license |
| Menus | Main and single player menus, driver, vehicle, cup and course selection, the VS and Battle select and rules pages with their animated layouts, select movies and footer help, options and Retro Rewind settings pages |
| Grand Prix | Offline cups with eleven CPU racers that drive and use items, course flyover, countdown, laps, race HUD and results |
| VS races | Solo Race and Team Race in two teams of six, a Rules page with class, CPU skill, vehicles, course order, items and 2 to 32 races, course choice between races, points and team totals |
| Battle | Balloon Battle and Coin Runners on the PAL and Retro Rewind stages, a Rules page with CPU skill, vehicles, stage order, items and 2 to 10 round wins, red and blue teams, Check Teams, stage choice between rounds, balloons, coins, revives and the round clock |
| Time Trials | Trial races, results, retry and ghost replay, the pause menu of an attempt, menus while watching a ghost or a replay, and Start Race from a watched staff ghost. Ghost replay is partial |
| Items | Items from the boxes, for example shells, bananas, Bob-ombs, Stars and Bullet Bills, place-based draws with the VS and Battle item rules, held and trailing items, hits and the kart reactions they cause, CPU item decisions and the roulette sounds |
| Racing | Kart physics and handling, drifting, mini-turbos, tricks, kart contacts, Retro Rewind's ultra mini-turbos, brake drift and fast fall, pause menu |
| Course objects | Waves, rising and falling water, water currents, escalators, sliding walls, flame poles, bulldozers, the casino roulette, falling volcano pieces, quicksand and dropping rings, all on the race clock. Cars, trucks and bomb cars on their routes. Retro Rewind objects shown only on some laps, sections or race progress, per racer |
| Item boxes | Fixed boxes and the kinds that follow a route, launch along one, sway along one or drop onto what lies below. A dropped box rides a moving rock, mushroom, falling piece or moving object |
| Race audio | Course music, final lap fanfare and faster music, finish fanfares by place or ghost result, Retro Rewind course streams split by checkpoints, engine sound, the Luigi Circuit audience, the item roulette and the battle countdown. Many other race sound effects are missing |
| Timing | Game logic on a fixed 59.94 Hz clock. Presentation interpolates toward a default target of 165 FPS, which is not guaranteed |
| Input | Keyboard and SDL3 gamepads. Tested with virtual SDL gamepads. The PS5 controls are a button mapping and were not tested on a physical controller |
| Not yet included | Online play, saving, other languages, 4:3, Retro Rewind's custom speed class and many race sound effects |

## Verification

All checks listed here ran on Linux. None of them ran on physical Wii
hardware, and they do not show exact parity with the original game.

### Current build

These checks ran offscreen with Mesa Zink and SDL's dummy audio device.

- **Tests.** With the PAL and Retro Rewind files supplied, CTest passed 58 of
  58 tests in strict Release builds with Clang and with GCC, and 58 of 58 with
  Clang AddressSanitizer and UndefinedBehaviorSanitizer, with leak checks
  disabled. Without game files CTest registers 44 tests.
- **Full play.** A virtual SDL gamepad drove 10 routes through the real menus,
  300,892 game updates in total, with no input mismatches. On each edition
  this finished one complete four-race Grand Prix cup, a two-race Solo VS
  series, a two-race Team VS series, one Balloon Battle round and one Coin
  Runners round, 20 races and rounds across both editions. The cups and VS
  series returned to the main menu, and the four battle rounds ran until time
  was up. Pause, controller reconnection and window focus were tested
  separately.
- **VS and Battle menus.** 32 scripted routes through the VS and Battle menus
  sent 75,200 inputs and gave the expected page changes. 156 frames of the
  select and rules pages match the player renders reviewed earlier. These
  renders are not identical to the original game.
- **Ghosts.** Watch and Challenge ghost positions agreed for 64 PAL and 394
  Retro Rewind ghosts. Only the supplied captures with a recorded finish time
  count for accuracy. Of those, ghost replay matched 3 of 3 on PAL and 7 of 14
  on Retro Rewind. Seven Retro Rewind ghosts did not reach the finish within
  their captures.
- **CPU items.** Replaying the CPU controllers on their own matched 95,084 CPU
  item update decisions and 127 draws from two races.

The sections below come from previous builds, before Battle, most items, the
new VS pages and item settings and the later handling, traffic and water
changes joined the player. They describe those builds and are kept for
reference. Their scripted routes and displays, which render frames, ran
offscreen with Mesa Zink on RADV and a Radeon RX 9070 XT and with SDL's dummy
audio device.

### Previous builds, field and comparison results

These results come from development runs before the migration checks below.

- **Courses and CPU racers.** 348 waypoint field tests loaded. The test
  driver finished 312 of them and 297 fields finished completely. CPU racers
  finished 3,627 of 3,828 races. They were returned to the track 10,905 times
  in total, and each such return is counted as a relocation.
- **Build comparison.** Ten scripted PAL and Retro Rewind Grand Prix and Time
  Trial routes, 50,000 frames in total, gave identical display hashes and
  identical WAV output in Clang Release, GCC Release, and Clang with
  AddressSanitizer and UndefinedBehaviorSanitizer.

### Previous build, standalone migration checks

- **Scripted displays.** The PAL and Retro Rewind editions each played 4,250
  scripted displays. The display hashes and WAV of each edition matched that
  edition's last playable standalone build before this migration, byte for
  byte.
- **Tests.** CTest passed 21 of 21 tests with GCC Release, Clang Release, and
  Clang with AddressSanitizer and UndefinedBehaviorSanitizer.

### Previous build, VS series, Time Trial menus and race music

- **Tests.** CTest passed 24 of 24 tests with GCC Release and Clang Release.
  The three new checks cover the series rules, points and course pages, the
  checkpoint music marks read from a small built course file, and a replayed
  Time Trial attempt after its last recorded frame.
- **Full series.** A virtual SDL gamepad drove the unmodified player through
  the real menus for a two-race series alone and in teams, on both editions.
  Every race finished, the team series stopped at the course page between
  races, and each series returned to the main menu. Replaying the recorded pad
  input gave identical logic, audio and display for every tick. The first two
  races of a Grand Prix cup also finished on both editions.
- **Menus and quitting.** Scripted routes reached the series rules and course
  pages, quit a series from the pause menu, and left it with Back from the
  course page before race 2. On the VS menu routes, Clang and GCC builds gave
  identical display hashes and WAV output.
- **Regressions.** Scripted Grand Prix drives gave the same display hashes and
  WAV as the previous build. Time Trial routes kept their display hashes
  except where the new pause and watch menus open. Their audio differs by the
  Time Trial grid music.
- **Time Trial menus.** 63 pause, watch, replay and results routes on both
  editions followed the expected page timelines frame for frame. Retry, Watch
  Replay and Start Race from a staff ghost started the expected race and music.
- **Race music.** Final lap and finish music were triggered on every finished
  race, and the Time Trial routes gave the same WAV output as the staged build
  that measured their music start times. On a Retro Rewind course split into
  numbered streams, each marked checkpoint changed the music once per race.

### Previous build, course objects and item boxes

- **Tests.** CTest passed 27 of 27 tests with GCC Release and Clang Release.
  The three new checks cover the Retro Rewind object conditions and the
  per-racer collision they lead to, the timed objects, and the moving,
  launched and dropped item boxes with which racer may take a box and where it
  is drawn. They also passed with AddressSanitizer and
  UndefinedBehaviorSanitizer.
- **Collision.** 13 long recorded Retro Rewind races were replayed query by
  query through the course collision. Twelve agreed with the recording on
  every compared query, and one still differs on about a hundred of its
  142,000 queries. The results were identical to the staged change before it joined
  the player.
- **Field races.** 13 courses with the new objects, moving boxes or earlier
  falls were each driven by a test driver and eleven CPU racers for up to
  26,000 frames and then run a second time, which repeated frame for frame.
  The test driver finished 9 races and the CPU racers 128 of 143.
- **Item boxes.** 19 courses with moving, launched or dropped boxes ran 4,000
  frames each. The number of boxes matched the course layout on every frame,
  no box was drawn twice and no position became invalid. Drawing extra frames and subframes
  never changed the race. Boxes moved through the flyover, grid and countdown,
  and racers took them where they were.
- **Routes.** 21 scripted PAL and Retro Rewind routes through Grand Prix
  drives, item use, pause, Time Trials, replays and VS series gave the same
  display hashes and WAV as the previous build. Seven routes drove through the
  real menus to courses with moving, launched or dropped boxes. Five of them
  changed from their race onward and two stayed the same, and a second run of
  each repeated it exactly. Clang and GCC gave identical display hashes and WAV
  on all 28 routes.

## Known limitations

- Only English, widescreen and the default unlock state are covered.
- Some menu pages and race effects still draw differently from the original.
  Check Teams and the battle stage group and stage choice pages are simple
  placeholder layouts. Rule counts change at once, and some page transitions
  are approximate.
- Many race sounds are missing, among them item use and hits, crashes, drifts,
  boosts, in-race voices and the battle finish sound.
- Live audio is not guaranteed to match sample for sample. The `--hash`
  WAV mix is the one used for comparisons.
- Time Trial ghost replay is partial. Ghosts can drift from their recorded
  line, and some Retro Rewind expert ghosts stop on their first lap.
- Course objects whose model data is not supported yet are skipped.
- Karts are not carried along by falling pieces, bulldozers, the roulette or
  quicksand, and Thwomp Desert's alternate state is missing.
- How a dropped item box follows a moving object was read from the original
  code and not measured. Dropped boxes on the wave road, the twisted road or a
  crane stay where they landed.
- The press and blocks around one launched box kind are not drawn and have no
  collision, and the ring's other collision files are not loaded.
- Kart physics, traffic and some item motions and effects are approximations.
  Traffic does not touch karts during the countdown.
- Half-pipe tricks are missing.
- With the fixed test driver one Retro Rewind course stops the driver on a
  raised wall, and no recording shows the original there. On another, neither
  the test driver nor any CPU racer finishes, as before these objects.
- VS CPU racers use the Grand Prix CPU driving, with the chosen skill as its
  difficulty level. How the original game tunes VS opponents was not measured.
- Battle teams alternate by entry order with you on red. The original team
  assignment is not ported. On PAL the battle vehicle page offers the full
  vehicle selection.
- Retro Rewind's Custom class plays like 100cc, and its own custom speed is
  not ported.
- In a previous build a random course order was covered by one scripted run
  per edition. A virtual gamepad with the pad script's manual steering played
  a two-race 100cc team series with bikes only and hard CPUs, finished both
  races and returned to the main menu on PAL and Retro Rewind. With automatic
  steering the second PAL race did not finish by tick 45000. None of this was
  checked on a physical controller or against the original game on a Wii.
- The Time Trial replay menu has no open and close sounds yet, because no
  recording of the original menu was available to time them.
- On Retro Rewind the first grid music of a VS series starts one mixer block
  early. A course's own final lap fanfare starts slightly later than in the
  original, and a pause during it delays the fast music by the whole pause.
- No physical gamepad was tested. Gamepad play was checked with virtual SDL
  gamepads.
- Other GPU drivers may round filtered textures differently from Zink.
