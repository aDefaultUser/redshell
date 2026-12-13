# RedShell guide

This guide covers the game files the player needs, the launcher, the player's
own options, controls, the offline modes, tests and the source layout. Everything here is tested
on Linux only.

## Game files

The player reads files and never a disc image. Extract the game partition of
your PAL disc (`RMCP01`) with any disc tool, for example Dolphin's Extract
Entire Disc. The folder you need is the one that directly holds `Boot`,
`Race`, `Scene` and `sound`. The launcher checks for the files in this list
before it starts.

- `Boot/Strap/eu/English.szs`
- `Scene/UI/Title.szs`
- `sound/revo_kart.brsar` and `sound/strm`
- `Race/Course`

Retro Rewind also needs the complete `RetroRewind6` folder of an existing
version 6.13.5 install. Copy it whole. Besides `UI`, `Assets`, `Tracks` and
`strm`, the player reads the course configuration files
`Binaries/ConfigRT.pul`, `Binaries/ConfigCT.pul` and `Binaries/ConfigBT.pul`,
the custom courses in `CT/Tracks`, the drivers in `Character` and the expert
ghosts in `Ghosts`. These are read as data. The player does not execute any
Wii binaries, including the mod's code files. The launcher checks for
`UI/Title.szs`, `Assets/ReplacedAssets.szs` and `Tracks` before it starts.

Both folders are read in place and never modified. Keep them in `build/`,
which Git ignores, or anywhere outside the repository.

## Launcher

`tools/play-standalone` builds the player when needed and starts it. It works
from any directory. The commands in this guide are run from the repository
root, and the default folders below are inside it. `tools/play-native` is an
older name for the same launcher and starts Retro Rewind when no edition is
given.

```sh
tools/play-standalone pal|retro [--route] [--files DIR] [--mod DIR] [PLAYER_OPTIONS...]
tools/play-standalone build [--cxx COMPILER] [-j JOBS]
```

| Option | Effect |
|---|---|
| `--route` | Adds the fixed menu inputs from `tools/routes/` that enter the first Grand Prix and skip the course flyover. Live input takes over from there |
| `--files DIR` | Folder of PAL game files. The default is `build/extracted/files`, or `$REDSHELL_FILES` when set |
| `--mod DIR` | `RetroRewind6` folder for `retro`. The default is `build/retrorewind/RetroRewind6`, or `$REDSHELL_MOD` when set |
| `build` | Builds without playing. `--cxx` reconfigures with another compiler, which later runs keep |

The player builds into `build/player`, or into `$REDSHELL_PLAYER_BUILD`. The
first build uses `clang++`, or `$CXX` when set. Every launch runs Ninja first,
so source changes are always picked up. The launcher refuses a folder that
holds a CMake build of some other source tree.

The launcher sets `MESA_LOADER_DRIVER_OVERRIDE=zink` and
`EGL_PLATFORM=surfaceless` unless you have set them yourself, because Mesa
Zink is the tested driver. With Zink it also sets `ZINK_DEBUG=noreorder`
unless `ZINK_DEBUG` is already set. Without it Zink can reorder some blended
draws when the player presents extra interpolated frames. Set `ZINK_DEBUG=`
(empty) or your own value to override it. Set `MESA_LOADER_DRIVER_OVERRIDE=`
(empty) to use your system's default OpenGL driver, which leaves `ZINK_DEBUG`
alone.

Options of the removed recompiled player, such as `--optimized`, `--port`,
`--riivolution` or `--nand-dir`, stop with an error.

## Player options

Anything after the launcher's own options goes to the player unchanged. You
can also run `build/player/native/startup FILES MOD_OR_DASH [OPTIONS]` directly,
with `-` in place of the mod folder for PAL. Running it directly skips the
launcher's driver settings above.

| Option | Effect |
|---|---|
| `--fresh`, `--saved` | Start with a new license or with the built-in existing one. PAL defaults to new and Retro Rewind to existing |
| `--fps native\|auto\|HZ` | Presentation rate target. The default aims for 165 interpolated frames per second, which is not guaranteed. `auto` follows the display and `native` shows only the 59.94 Hz game frames |
| `--press FIRST[-LAST]:CONTROL[+CONTROL]` | Holds controls over a range of game frames, together with live input |
| `--show COUNT OPENING TITLE` | Opens a window that stops after COUNT frames, with confirms at the two given frames (0 for none) |
| `--hash COUNT OPENING TITLE` | Runs without a window and prints the SHA-256 of each 608×456 frame |
| `--wav PATH` | With `--hash`, also writes the stereo 32 kHz mix |

`--press` accepts `A`, `B`, `1`, `2`, `plus`, `L`, `R`, `brake`, `drift`,
`up`, `down`, `left`, `right`, `trickup`, `trickdown`, `trickleft` and
`trickright`. Game logic always advances on the same fixed clock, so a
scripted route makes the same choices in a window and with `--hash`.

```sh
tools/play-standalone pal --route --fps 144
tools/play-standalone retro --route --hash 3600 0 0 --wav retro.wav >retro.tsv
```

## Controls

| Action | Keyboard | PS5 controller |
|---|---|---|
| Confirm, accelerate | Enter, Space, A, Z or 2 | Cross |
| Back, also brakes in a race | Backspace, B, X or 1 | Circle |
| Brake | S | L2 |
| Steer, move | Arrow keys | Left stick or D-pad |
| Drift | D or Shift, or E in a race | Square or R2, or R1 in a race |
| Use item, previous costume | Q | L1 |
| Next costume | E | R1 |
| Pause, plus | Tab or + | Options |
| Trick | Up or Down arrow, or I, K, J, L (keypad 8, 2, 4, 6) | D-pad up or down, or a right stick flick |

The PS5 column is the button mapping. The player was tested with virtual SDL
gamepads and has not been tried on a physical PS5 controller or any other
physical gamepad. Other SDL3 gamepads use the same positions. Escape or
closing the window quits. Input pauses while the window is unfocused. A trick
needs a fresh press in the air or up to 14 frames before takeoff, and left or
right steering never asks for a sideways trick.

Hold Up while you use an item to throw it forward and Down to drop or throw it
behind you. On Retro Rewind, holding accelerate, brake and drift together
brake drifts while the kart is on the ground with manual drift and is not
boosting or on a boost ramp. 200cc and 500cc always allow it. The other
classes allow it outside Time Trials when the Brake Drifting setting among the
Retro Rewind settings is on. In 200cc and 500cc the left stick held up in the
air also makes the kart fall faster. Only the analog stick tilts the kart in
the air.

## Offline modes

The single player menu offers Grand Prix, Time Trials, VS races and Battle.
All of them run offline against CPU racers or ghosts, and nothing is saved.

**VS races.** Choose VS and a page with Solo Race, Team Race and Rules opens.
Rules opens the rules page with Class, CPU, Vehicles, Course, Items and Races.
Retro Rewind labels some rows its own way, for example CPU Vehicles, Courses
and Race Count. Both pages play their animations, the select page shows a
movie for each game, and the footer shows help for the focused choice.
Up and Down pick a row. Left and Right move along a row, and Confirm takes the
option under the cursor and moves to the next row. Leaving a row with Up or
Down keeps its earlier choice. Races changes at once and steps through 2, 3,
4, 5, 8, 10, 12, 16 and 32 races. OK or Back returns to the select page and
keeps your rules for Solo Race and Team Race.

- Class is 50cc, 100cc or 150cc on PAL, and 500cc, 200cc, 150cc or Custom on
  Retro Rewind. Custom currently plays like 100cc. 150cc is the default.
- CPU skill is Easy, Normal or Hard, and Vehicles is All, Karts or Bikes.
- Course is Choose, Random or In Order.
- Items is Recommended, Frantic, Basic or None. Retro Rewind names the first
  three Balanced, Aggressive and Strategic. None plays without item boxes.

Team Race plays in two teams of six. On PAL a Check Teams page follows the
driver page. Then come the vehicle and drift pages. With Choose you pick a cup
and a course before every race, plus the course version on Retro Rewind. After
each race the results, the series totals and in team play the team totals
follow, then Next starts the next race or returns to the course choice. Back
on the course choice of a later race, or Quit in the pause menu, leaves the
series for the main menu.

**Battle.** Choose Battle and a page with Balloon Battle, Coin Runners and
Rules opens. The battle rules are CPU, Vehicles, Stage, Items and Wins. Stage
is Choose, Random or In Order, Items has Recommended, Frantic and Basic, and
Wins changes at once and steps through 2, 3, 4, 5, 8 and 10. Retro Rewind
labels Wins as Win Count. Rounds continue until one side has that many round wins. PAL
battles are always red against blue. On Retro Rewind everyone plays alone
unless the Team Battle setting among the Retro Rewind settings is turned on.
Check Teams follows the driver page in every battle. With Choose you pick a
stage group and then a stage before each round, and the group page shows the
round wins and points from the second round on. Check Teams and the stage
group and stage pages still use simple placeholder layouts.
Balloon Battle gives everyone three balloons, and a racer who loses the last
one comes back after a short wait. Coin Runners counts coins, and hits and
falls drop some of them. The last ten seconds of a round count down with
tones.

**Time Trials.** The pause menu of an attempt offers Continue, Retry, Change
Course, Change Character and Quit. Watching a staff or expert ghost has its
own menu, and Start Race there races that ghost with the driver, vehicle and
handling you picked. After a finish you can retry, watch your attempt as a
replay or pick another course or character. Retry on PAL races the attempt you
just drove, and on Retro Rewind the course's expert ghost while one exists.
Ghost replay is partial. A ghost can drift from its recorded line, and some
Retro Rewind expert ghosts do not reach the finish.

**Items.** Item boxes give you and the CPU racers items such as shells,
bananas, Bob-ombs, Stars and Bullet Bills, and the CPU racers decide on their
own when to use theirs. Which items you get depends on your place and on the
Items rule in VS races and battles. Hits spin, flip or flatten karts, and
Stars, Mega Mushrooms and Bullet Bills knock others aside. The roulette plays its sound while it spins and when it
stops. Some item motions are approximations.

**Courses.** Waves, rising and falling water, water currents, escalators,
sliding walls, flame poles, bulldozers, the casino roulette, falling volcano
pieces, quicksand and dropping rings move with the race, and karts collide
with them where they stand. Cars, trucks and bomb cars drive their routes on
the courses that have them and hit karts in their way. Retro Rewind
courses can show some objects only on certain laps, in certain sections or at
a certain race progress, and each racer then meets only the objects its own
standing shows. Besides the fixed item boxes there are boxes that follow a
route, boxes launched in turn along a route, boxes that sway along one and
boxes that drop onto the ground or object below their marker. A dropped box on
a moving rock, mushroom, falling piece or moving object rides along with it.
Time Trials have no item boxes.

**Race music.** The final lap fanfare starts with the last lap and the faster
course music follows it. Each race you drive ends with a finish fanfare that
depends on your place. In a PAL Time Trial against a ghost it depends on whether
you beat the ghost. A watched ghost or replay starts over at its finish without
a new fanfare. On Retro Rewind a course's own replacement streams are used when
the mod supplies them, and courses that split their music into numbered parts
move to the next part at the checkpoints the course marks for it.

## Building and testing by hand

```sh
cmake -S . -B build/check -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/check
ctest --test-dir build/check --output-on-failure
```

The build needs CMake 3.25 or newer, Ninja, GCC or Clang, and development
packages for SDL3, OpenSSL 3, OpenGL with EGL. All targets compile with
`-ffp-contract=off` so floating-point results match between compilers.

CTest runs the gameplay module tests and the native `check_*` programs. They
cover Time Trials and ghosts, VS series and battle menus, battle scoring,
items and item boxes, CPU item choices, driving and handling, course objects,
traffic, checkpoint routes, the item HUD and the race sound cues. None of them
need game files.

Two optional CMake cache variables add checks that read your own copies.

| Variable | Adds |
|---|---|
| `-DREDSHELL_FILES=DIR` | Checks on the extracted PAL files, such as the item tables, kart data, battle stages, racer looks and race sounds |
| `-DREDSHELL_MOD=DIR` | With `REDSHELL_FILES`, matching checks on the `RetroRewind6` folder, such as its battle stages and item tables |

```sh
cmake -S . -B build/check -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DREDSHELL_FILES="$PWD/build/extracted/files" -DREDSHELL_MOD="$PWD/build/retrorewind/RetroRewind6"
```

`check_items` also takes `--course`, `--geometry`, `--decide`, `--roulette` and
`--tables` for checks on your own files. `check_audio` compares the startup mix with four
reference WAV files and only runs by hand.

```sh
build/check/native/check_audio FILES/sound/revo_kart.brsar pal.wav retro.wav pal-idle.wav retro-idle.wav
```

## Source layout

| Path | Contents |
|---|---|
| `native/` | The player (`startup`). Opening, title, menus, race, renderers, audio, input and presentation |
| `native/menu/` | Menu pages and flows, including the VS and Battle pages |
| `native/race/` | Course loading and drawing, kart physics, CPU racers, items, traffic, battles, HUD and Time Trial ghosts |
| `native/logic/` | Menu, series, battle and license logic without rendering |
| `gameplay/modules/` | Portable gameplay modules, each a header with its own test |
| `gameplay/replay.cpp` | `replay`, which runs recorded numeric gameplay traces through the modules |
| `tools/` | Launcher and Grand Prix routes |

`native/intro.cpp` builds a small `intro` program that prints frame hashes of
the opening screen from its archive alone, for checking that renderer in
isolation.

## Legal notice

RedShell is an independent project and is not affiliated with or endorsed by
Nintendo or the Retro Rewind team. No game binaries, assets, mod files,
console keys or saves are part of this repository, and the player does not
execute the original Wii binaries. Supply your own legally obtained copies.
