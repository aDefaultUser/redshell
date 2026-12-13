# RedShell guide

This guide covers the game files the player needs, the launcher, the player's
own options, controls, tests and the source layout. Everything here is tested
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
Zink is the tested driver. Set `MESA_LOADER_DRIVER_OVERRIDE=` (empty) to use
your system's default OpenGL driver.

Options of the removed recompiled player, such as `--optimized`, `--port`,
`--riivolution` or `--nand-dir`, stop with an error.

## Player options

Anything after the launcher's own options goes to the player unchanged. You
can also run `build/player/native/startup FILES MOD_OR_DASH [OPTIONS]` directly,
with `-` in place of the mod folder for PAL.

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
gamepads and has not been tried on a physical PS5 controller. Other SDL3
gamepads use the same positions. Escape or closing the window quits. Input pauses while the window is unfocused. A trick needs a fresh press
in the air or up to 14 frames before takeoff, and left or right steering never
asks for a sideways trick.

## Building and testing by hand

```sh
cmake -S . -B build/check -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/check
ctest --test-dir build/check --output-on-failure
```

The build needs CMake 3.25 or newer, Ninja, GCC or Clang, and development
packages for SDL3, OpenSSL 3, OpenGL with EGL. All targets compile with
`-ffp-contract=off` so floating-point results match between compilers.

CTest runs the eighteen gameplay module tests plus `check_trial`,
`check_items` and `check_hud_item`. `check_items` also takes `--course`,
`--geometry`, `--decide` and `--roulette` for checks on your own files.
`check_audio` compares the startup mix with four reference WAV files and only
runs by hand.

```sh
build/check/native/check_audio FILES/sound/revo_kart.brsar pal.wav retro.wav pal-idle.wav retro-idle.wav
```

## Source layout

| Path | Contents |
|---|---|
| `native/` | The player (`startup`). Opening, title, menus, race, renderers, audio, input and presentation |
| `native/race/` | Course loading and drawing, kart physics, CPU racers, items, HUD and Time Trial ghosts |
| `native/logic/` | Menu and license logic without rendering |
| `gameplay/modules/` | Eighteen portable gameplay modules, each a header with its own test |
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
