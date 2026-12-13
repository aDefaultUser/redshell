<p align="center">
  <img src="assets/redshell.png" alt="RedShell logo" width="144" />
</p>

<h1 align="center">RedShell</h1>

<p align="center">
  A native C++ Mario Kart Wii player for Linux that runs from your own PAL disc files.
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#retro-rewind">Retro Rewind</a> ·
  <a href="docs/guide.md#controls">Controls</a> ·
  <a href="docs/guide.md">Guide</a> ·
  <a href="PROGRESS.md">Progress</a>
</p>

RedShell is a partial, readable C++20 implementation of the English widescreen
PAL release (`RMCP01`) and of Retro Rewind 6.13.5 on top of it. It reads the
game's own data files and draws them with OpenGL. It does not execute the
original Wii binaries, uses no emulator and needs no console keys.

## Status

**Playable offline on Linux, with gaps.** The player covers the opening, the
license screens, the menus, offline Grand Prix against eleven CPU racers,
results, VS races alone or in two teams, Balloon Battle and Coin Runners,
Time Trials with ghost replay and the pause menu. Races have kart handling,
tricks, items for you and the CPU racers, item boxes, course traffic and
moving or timed course objects. Game logic runs on a fixed 59.94 Hz clock.
By default the window aims for 165 interpolated frames per second. That is a
presentation target, and the rate you get depends on your display and
machine.

**Known gaps.** A few menu pages, such as Check Teams, use simple placeholder
layouts. Kart physics, traffic and items are approximate in places, many race
sound effects are missing, and Time Trial ghost replay is partial. Online
play, saving, other languages and 4:3 are not included. No physical gamepad
was tested.
Results come from local Linux runs. They were not compared with physical Wii
hardware and are not claimed to match the original exactly. See
[PROGRESS.md](PROGRESS.md) for what is covered, what was tested and the known
limitations.

## Quick start

You need Linux, CMake 3.25 or newer, Ninja, Clang or GCC with C++20 support,
and development packages for SDL3, OpenSSL 3, OpenGL 4.5 and EGL.

1. Extract the PAL disc you own so that one folder holds its game files
   (`Boot`, `Race`, `Scene`, `sound` and so on). Put that folder at
   `build/extracted/files`, or pass it with `--files DIR`.
2. Build and play. The launcher works from any directory, and the commands
   in this README are run from the repository root.

```sh
tools/play-standalone pal
tools/play-standalone pal --route    # enter the first Grand Prix through the menus
```

The launcher builds the player into `build/player` the first time and rebuilds
whatever changed on later runs. `tools/play-standalone build --cxx g++` picks
another compiler. The [guide](docs/guide.md#launcher) lists every option.

### Retro Rewind

Use the complete `RetroRewind6` folder of an existing Retro Rewind 6.13.5
install, unchanged. Besides `UI`, `Assets`, `Tracks` and `strm`, the player
reads the course configuration in `Binaries/ConfigRT.pul`, `ConfigCT.pul` and
`ConfigBT.pul`, plus `CT/Tracks`, `Character` and `Ghosts`. It reads these
files as data and does not execute any Wii binaries. Put the folder at
`build/retrorewind/RetroRewind6`, or pass it with `--mod DIR`. It also needs
the PAL files above.

```sh
tools/play-standalone retro --route
```

## Controls

Keyboards and gamepads work at the same time. The player was tested with
virtual SDL gamepads and has not been tried on a physical PS5 controller or
any other physical gamepad. The PS5 names below describe the button mapping.
The left stick or D-pad steers, Cross accelerates and confirms, Circle goes
back, L2 brakes, Square, R2 or R1 drifts in a race, L1 uses an item and
Options pauses. On a keyboard use the arrow keys to steer, Enter or A to
confirm, Backspace or B to go back, S to brake, D, Shift or E to drift, Q for
an item and Tab to pause. Tricks, item aiming, costumes and the rest are in
the [guide](docs/guide.md#controls).

## Tests

```sh
cmake -S . -B build/check -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/check
ctest --test-dir build/check
```

CTest runs the gameplay module tests and the native checks for menus, series,
battles, items, courses, driving and audio cues. None of them need game files.
Add `-DREDSHELL_FILES=DIR` with your extracted PAL files, and optionally
`-DREDSHELL_MOD=DIR` with the `RetroRewind6` folder, to the first command to
also run the checks that read your own copies. The
[guide](docs/guide.md#building-and-testing-by-hand) has the details.

## Legal notice

RedShell is an independent project and is not affiliated with or endorsed by
Nintendo or the Retro Rewind team. This repository contains no game or mod
files, console keys, saves or captures. Use your own legally obtained copies
and keep them out of the repository. The `.gitignore` covers `build/` and
`keys/` for that reason.
