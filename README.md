<p align="center">
  <img src="assets/redshell.png" alt="RedShell logo" width="144" />
</p>

<h1 align="center">RedShell</h1>

<p align="center">
  Build and play Mario Kart Wii natively on Linux from your own PAL disc.
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#retro-rewind-and-other-pulsar-mods">Retro Rewind</a> ·
  <a href="docs/guide.md#controls">Controls</a> ·
  <a href="#local-decompilation">Source recovery</a> ·
  <a href="docs/guide.md">Guide</a> ·
  <a href="PROGRESS.md">Progress</a>
</p>

RedShell translates the game's PowerPC code into C++20 on your machine.
Clang compiles it into a native executable. The runtime handles Wii system
calls, renders with Vulkan and uses SDL3 for audio, keyboards and gamepads.

## Status

**Playable on Linux.** PAL `RMCP01` runs through menus, movies and races with
music and sound effects. Retro Rewind v6.13.5 loads custom tracks and saves
settings. Scripted two- and four-player races reached split-screen.

**Still in testing.** A separate [Retro WFC build](docs/guide.md#retro-wfc-online)
signed in successfully. Public matchmaking, a completed online race, other
[retail regions](docs/guide.md#disc-regions) and [native Windows and macOS runs](docs/guide.md#other-hosts)
remain unverified. See the
[support matrix](PROGRESS.md#support-matrix) and [known limitations](docs/guide.md#known-limitations).

## Quick start

Run these commands from the repository root on Linux. You'll need stable Rust
with Cargo, CMake 3.25+, Ninja, Clang with C++20, a Vulkan driver and development
packages for SDL3, Vulkan, shaderc, OpenSSL 3, zlib and GoogleTest.

1. Supply your own PAL disc ISO and put your console's Wii common key in
   `keys/wii-common-key.bin` (16 raw bytes or 32 hex characters).
2. Create `build/symbols/` for the two raw symbol maps from doldecomp/mkw.
   In that directory, save [main.dol symbols](https://github.com/doldecomp/mkw/blob/main/config/RMCP01/symbols.txt)
   as `symbols.txt` and [StaticR.rel symbols](https://github.com/doldecomp/mkw/blob/main/config/RMCP01/module/symbols.txt)
   as `rel_symbols.txt`. Both are needed to boot.
3. Replace the ISO path below and extract the disc once. Then choose
   [PAL](#build-and-play-pal) or [Retro Rewind](#retro-rewind-and-other-pulsar-mods).

```sh
cargo build --release
./target/release/redshell extract "/path/to/RMCP01.iso" --out build/extracted
```

### Build and play PAL

```sh
./target/release/redshell lift build/extracted --out build/generated \
    --symbols build/symbols/symbols.txt --rel-symbols build/symbols/rel_symbols.txt \
    --hle runtime/hle/imports.txt
cmake -S . -B build/cmake -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_BUILD_TYPE=Release -DREDSHELL_GENERATED_DIR="$PWD/build/generated"
cmake --build build/cmake
./tools/play-native pal
```

### Retro Rewind and other Pulsar mods

Use the same extraction and your own mod files. Follow the
[Retro Rewind build steps](docs/guide.md#retro-rewind-and-other-pulsar-mods)
to compile a separate player with the mod's patches. Launch it with the
same Riivolution XML you used to build it.

```sh
./tools/play-native retro
```

The [launcher](tools/play-native) looks for `build/retrorewind/riivolution/RetroRewind6.xml`.
Set `REDSHELL_RETRO_XML` if your XML lives elsewhere. Each build keeps its
own saves under `build/play/`.

## Controls

Press **Enter** to confirm on GameCube or **2** in Retro Rewind's Wii Remote
menus. Steer with the arrow keys or a gamepad's left stick. See the
[control map and multiplayer setup](docs/guide.md#controls).

## Native play at high refresh rates

The launcher targets 165 FPS by interpolating 3D motion between game frames.
The simulation stays near 60 Hz. Append [`--fps 144`](docs/guide.md#windowed-player) to change the cap or
`--fps native` to show only game frames.

| Race start | Standard FPS | Recovered FPS | Optimized FPS | Optimized modules FPS | Module game Hz |
|---|---:|---:|---:|---:|---:|
| PAL | 126.2 | 82.6 | 150.4 | 157.3 | 59.91 |
| Retro Rewind | 165.0 | 164.4 | 164.0 | 165.4 | 59.90 |

These are 13-second averages on Linux with a Radeon RX 9070 XT, a 1280×720
window, 2× internal resolution, 1× MSAA, 8× AF and SDL's dummy audio device.
Presented FPS counts frames submitted successfully to Vulkan. Your monitor
and compositor determine how many you see. Performance varies by race.
The recovered and optimized runs included local replacements. The optimized
runs used [profile-guided optimization](docs/guide.md#profile-guided-optimization)
and CPU affinity on a Ryzen 9 9950X3D. See the [full results](PROGRESS.md#native-frame-rates)
or [measure a run](docs/guide.md#measuring-performance).

## Local decompilation

After `redshell lift`, you can build a second player from more readable C++.
The recovery tools turn branches into loops and conditionals, extract integer
functions with ordinary C++ parameters and index every entry by source line.
Use Python 3.10+ and choose the version you lifted.

```sh
./tools/build-recovered pal
./tools/play-native pal --recovered

./tools/build-recovered retro
./tools/play-native retro --recovered
```

For a CPU-specific build, run `./tools/build-optimized pal` after recovery
and launch with `./tools/play-native pal --optimized`. Substitute `retro`
for the mod.

### Native gameplay modules

The [standalone C++20 build](port/CMakeLists.txt) runs local gameplay modules
without a Wii runtime, disc, lift or graphics driver. Eighteen modules have
been tested locally, including controller input, menu transitions, HUD updates,
race starts, checkpoints, kart movement and Retro Rewind rules. A headless
replay matched 2,593 recorded race updates across the two versions.

A separate local C++20 program draws the menus directly from the supplied
disc and mod files. It runs no translated code and reads no reference
recordings. Clang and GCC builds each matched all 1,580 fixed-clock display
retraces per edition, from the opening through engine class selection.
Driver, vehicle and later screens are still in progress, so it cannot run
a race yet. Course loading and track rendering have only been checked in
isolation. See the [frame and audio checks](PROGRESS.md#display-and-audio-comparisons)
for the tested routes and remaining visual differences in races.
The frame rates above measure only the launcher builds.

**The full game still uses static recompilation.** The playable builds call the
new code through adapters and depend on generated C++ for the remaining
systems. Game-specific modules and recordings stay private. See the
[measured coverage](PROGRESS.md#native-gameplay-modules),
[module build instructions](tools/DECOMPILATION.md#standalone-gameplay-modules)
and [runtime architecture](docs/guide.md#architecture).

## Legal and clean-room notice

RedShell is independent of Nintendo. This repository includes no game or mod
files, console keys or generated game code. Use your own legally obtained
copies and keep these files private. The [build instructions](docs/guide.md#build-inputs)
use Git-ignored directories for keys (`keys/`) and local outputs (`build/`).
