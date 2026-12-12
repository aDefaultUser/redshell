# RedShell guide

Start with the [Linux quick start](../README.md#quick-start) to extract your
PAL disc. Build the [base game](../README.md#build-and-play-pal), the
[Retro Rewind player](#retro-rewind-and-other-pulsar-mods) or both. The
examples below run from the repository root.

* **Play** · [Launcher](#native-play-at-high-refresh-rates) · [Controls](#controls) · [Performance](#measuring-performance) · [Retro WFC](#retro-wfc-online)
* **Configure** · [Options](#useful-options) · [Disc regions](#disc-regions) · [Other hosts](#other-hosts)
* **Develop** · [Build inputs](#build-inputs) · [Tests](#testing-and-headless-boot) · [Local decompilation](#local-decompilation) · [Architecture](#architecture) · [Limitations](#known-limitations)

## Native play at high refresh rates

After building, run the [launcher](../tools/play-native) for the version you want.
Close the window to quit.

```sh
./tools/play-native pal
./tools/play-native retro
```

The launcher forwards extra [player options](#useful-options) after its
defaults. For instance, `./tools/play-native pal --fps 144` changes the cap
and `./tools/play-native retro --fps native` turns off interpolation.
After [building recovered C++](../tools/DECOMPILATION.md#build-and-play-recovered-c),
put `--recovered` directly after `pal` or `retro` to select that player.
All players for a given version use the same save directory by default.

| Setting | Launcher | Direct `redshell_play` |
|---|---|---|
| Window and timing | 1280×720, 16:9, PAL60 | 1280×720, 16:9, PAL60 |
| Internal resolution | 2× | 3× |
| MSAA / anisotropic filtering | 1× / 8× | 2× / 16× |
| Presentation | 165 FPS cap | Uncapped |
| Controller | GameCube for PAL, both for Retro Rewind | GameCube |

Each launch runs under `build/play/pal` or `build/play/retro`, with its own
`nand` save directory. Relative output paths resolve there. The launcher
unsets `REDSHELL_KEYS_BIN` and `REDSHELL_NET_TRACE` and does not automatically
load the repository's `keys/keys.bin`. Direct runs use their own working
directory and [key lookup rules](#useful-options).

### Measuring performance

The window title shows presented FPS, the game's frame rate in Hz, speed as
a percentage of the selected console timing and the internal resolution scale.
Extra presentations interpolate 3D motion. Simulation and audio follow the
console clock. A successful Vulkan presentation can still be superseded
before the display refreshes.

Use `--measure-from N` to start counting at video retrace N. On exit, the
player prints the measured interval separately from the full-session average.
For example, this measures 720 retrace intervals, about 12 seconds at PAL60.
The scene depends on your inputs and saves.

```sh
./tools/play-native pal --measure-from 3870 --frames 4590
```

The [race benchmarks](../PROGRESS.md#native-frame-rates) cover short scripted
intervals. The original 13-second runs used SDL's dummy audio device and
dropped no audio frames. Including boot, menus and loading lowered their session averages
to 98.8 presented FPS for PAL and 123.5 for Retro Rewind.

### Profile-guided optimization

Clang can use execution counts from a headless run to optimize the
[recovered sources](../tools/DECOMPILATION.md#build-and-play-recovered-c)
for the CPU on this machine. Install a matching version of `llvm-profdata`
and Clang's profiling runtime. After `tools/build-recovered`, run the pair
for the version you want.

```sh
./tools/build-optimized pal
./tools/play-native pal --optimized

./tools/build-optimized retro
./tools/play-native retro --optimized
```

The [build script](../tools/build-optimized) compiles an instrumented
`redshell_boot`, runs it for 1,500 retraces and uses the profile to build
a separate player under `build/native/<version>/optimized`. The default
session samples startup. To profile a race, append the same `--frames`,
`--press` and controller options you use for a [headless run](#headless-player).
The script starts in a fresh directory under `build/native/<version>/profile`
with its own saves. Use absolute paths for extra inputs. If you supply
`--nand-dir`, use a disposable test copy.

Keep the profile with the build. Repeat training after changing the recovery
inputs or the mod. The build applies execution counts to game code, Wii
system handlers and shared boot code. Speed depends on the training route,
machine and scene.

## Controls

| Wii / GameCube button | Keyboard | Gamepad |
|---|---|---|
| A | Enter, Space, Z | South (A / Cross) |
| B | Escape, Backspace, X | East (B / Circle) |
| X / Y (GameCube) | C / V | West / North |
| Start / + | Tab | Start |
| - | Minus | Back |
| Home | H | Guide |
| D-pad and stick | Arrow keys, WASD | D-pad, left stick |
| C-stick | I, J, K, L | Right stick |
| L / R | Q / E | Left / right trigger |
| Z (GameCube) | Shift | Right shoulder |
| 1 / 2 (Wii Remote) | 1 / 2 | Left / right shoulder |

The standalone player defaults to a GameCube controller. With
`--controller wiimote` the remote is held sideways, so the d-pad follows the screen.
In Wii Remote mode (`--controller wiimote` or `--controller both`) the remote is a Wii
Wheel. A gamepad's left stick tilts its emulated accelerometer to steer, while the
D-pad stays separate for tricks.

With `--players 2` to `4`, players without the keyboard get a gamepad first.
The next gamepad shares a player with the keyboard. A gamepad keeps its
player across hotplugs, and one beyond the player count waits as a spare. Offline Retro
Rewind races have been checked with two and four scripted Wii Remotes. To press
2 on the second remote during frames 1380 to 1385, use
`--controller wiimote --players 2 --press P2:1380-1385:2`.

## Retro Rewind and other Pulsar mods

Complete the [extraction steps](../README.md#quick-start) first. You can
skip compiling the unmodified game. Keep your Retro Rewind v6.13.5 files in
their original SD card layout under `build/retrorewind/`. If you keep them
elsewhere, change the XML path below and set `REDSHELL_RETRO_XML` again in
each new shell before launching.

```sh
export REDSHELL_RETRO_XML="$PWD/build/retrorewind/riivolution/RetroRewind6.xml"
./target/release/redshell lift build/extracted --out build/generated-rr \
    --symbols build/symbols/symbols.txt --rel-symbols build/symbols/rel_symbols.txt \
    --hle runtime/hle/imports.txt --riivolution "$REDSHELL_RETRO_XML"
cmake -S . -B build/cmake-rr -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_BUILD_TYPE=Release -DREDSHELL_GENERATED_DIR="$PWD/build/generated-rr"
cmake --build build/cmake-rr
./tools/play-native retro
```

Press **2** to confirm in Wii Remote menus. On the character screen A and B
change skins. The mod stores settings under `/shared2/Pulsar/RetroRewind6` in
the NAND sandbox. To play split-screen, run
`./tools/play-native retro --controller wiimote --players 2` or use
`--players 4`, then choose Multiplayer.

### Riivolution and Kamek

At build time, `--riivolution` links the selected `<memory>` patches and the
Kamek module next to the loader (`Code.pul`) into the game. At run time the
same XML maps the mod's files and folders onto the disc. After changing the
mod version or patch choices, repeat the lift and rebuild the player.

* Paths in the XML are relative to the SD card root, by default the parent of the
  XML's directory (`--riivolution-root DIR` changes it). Missing optional files are
  skipped with a note.
* With no `--riivolution-choice "OPTION=CHOICE"`, a `Pack` option is enabled and other
  options use their `default` attribute. An empty choice disables an option. Pass the
  same choices to `lift` and to `redshell_boot`/`redshell_play`.
* The PAL loader allocates the module from the game's system heap at the end
  of `EGG::BaseSystem::initMemory` (0x803992E0). Retro Rewind's integrity
  checks depend on this placement. `--kamek PATH`, `--kamek-region`,
  `--kamek-base`, `--kamek-heap` and `--kamek-hook` override the defaults.
  `--kamek-base 0x81600000` reserves the top of MEM1.
* Hand-written hooks that return through a rewritten LR (a constant, an offset, or a
  branch back into the caller) or through CTR (`mflr; addi; mtctr; bctr`) are
  recognized and lifted as jumps, as are constant `lis/ori; mtctr; bctrl` calls.
  `lift_report.txt` lists them.

## Retro WFC (online)

Sign-in has been demonstrated. Public matchmaking and race completion remain
unverified. The offline launcher needs no console identity dump.

Retro Rewind downloads a signed WiiLink WFC payload that patches the game.
Static recompilation requires the same payload at build time. For PAL, place
your copy of `rwfc-payload-RMCPD00.bin` under `build/` and your console's
`keys.bin` under `keys/`. Set `REDSHELL_RETRO_XML` as in the
[mod build](#retro-rewind-and-other-pulsar-mods) and use a separate player.

```sh
./target/release/redshell lift build/extracted --out build/generated-rr-wfc \
    --symbols build/symbols/symbols.txt --rel-symbols build/symbols/rel_symbols.txt \
    --hle runtime/hle/imports.txt --riivolution "$REDSHELL_RETRO_XML" \
    --rwfc-payload build/rwfc-payload-RMCPD00.bin
cmake -S . -B build/cmake-rr-wfc -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_BUILD_TYPE=Release -DREDSHELL_GENERATED_DIR="$PWD/build/generated-rr-wfc"
cmake --build build/cmake-rr-wfc
./build/cmake-rr-wfc/redshell_play --extracted build/extracted \
    --generated build/generated-rr-wfc --riivolution "$REDSHELL_RETRO_XML" \
    --controller both --nand-dir build/nand-rr-wfc --keys-bin keys/keys.bin
```

* The payload is relocated at a fixed MEM1 address (`--rwfc-base`, default
  0x81680000). The MEM1 arena ends below it. The lifter applies its patches
  after the Riivolution and Kamek patches, in console order.
  `lift` prints the payload version, the patches that override earlier ones and the
  SHA-256 of the payload body.
* When the game hands its download to the payload (after checking the server's RSA
  signature), RedShell checks that the download is the lifted payload (same size and
  body SHA-256) and enters it at its patch-free `StaticEntry`. A different payload
  stops the game with "Retro WFC payload from server does not match the lifted
  payload". Update your local payload and rebuild.
* `REDSHELL_NET_TRACE=1` prints name lookups, connections and the start of what each
  guest socket sends and receives. Keep these logs private.

## Useful options

### Shared player and headless options

* `--controller gc|wiimote|both` picks the emulated controller (default `gc`).
* `--players 1-4` connects that many local players (default 1), each with the
  controller `--controller` picks in their own port or channel.
* `--press [P1-4:]FIRST-LAST:BUTTON[+BUTTON...]` holds buttons over a range of frames,
  for player 1 unless prefixed with `P2:` to `P4:`. Buttons are
  `A B X Y Start Minus Home Up Down Left Right L R Z 1 2 C`, and `+` on its own means
  Start / plus.
* `--efb-readback` also writes each EFB texture copy to guest memory in its texture
  format, as the console does, for games that read copies on the CPU. Each copy then
  waits for the GPU, so it is off by default. `redshell_boot` needs `--render` for it.
  The summary counts the copies read back.
* `--screenshot FRAME:PATH.png` saves the displayed frame.
* `--mod-dir DIR` overlays files on top of the disc.
* `--riivolution XML` applies a Riivolution XML's file and folder patches (see above).
* `--nand-dir DIR` holds the NAND sandbox where saves are written.
* `--keys-bin PATH` loads a BootMii/Dolphin `keys.bin` (1024 bytes) dumped from your
  own console. `/dev/es` signs with its console key, which online services such as
  Retro WFC check at sign-in. Without the flag, `$REDSHELL_KEYS_BIN` and then
  `keys/keys.bin` are used if present. Offline play works without this dump.

Each NAND sandbox is one console. On first boot RedShell gives it a regional product code
and serial number, a MAC address and a registered Wii number, and keeps them in
`redshell_identity.txt` and the WiiConnect24 configuration, so the console looks the
same to online services on every boot. A NAND imported from a real console keeps its own
`setting.txt` and Wii number. Network requests go to the host's sockets (IPv4).

### Windowed player

* `--scale 1-4` sets the internal resolution as a multiple of the 640x528 EFB
  (default 3, so 1920x1584).
* `--msaa 1|2|4` sets the EFB's samples per pixel (default 2 here, 1 in
  `redshell_boot`). EFB copies, the
  displayed frame and interpolated frames are all resolved from the multisampled EFB.
  A device without that sample count gets the nearest lower one. 4 smooths edges
  further but costs almost half the frame rate at 3x, and at 4x MKW's pixel format
  switches (every one rewrites the whole EFB) can hold up a loading frame long enough
  to drop audio.
* `--af 1-16` sets anisotropic filtering of mipmapped textures (default 16 here, 1 in
  `redshell_boot`). The device caps the maximum. Set it to 1 to turn it off.
* `--copy-filter` keeps the display copy's vertical filter above 1x. MKW programs the
  deflicker blur meant for interlaced TVs (taps 7 7 12 12 12 7 7), which only softens
  a scaled picture, so by default its taps are folded into the center line. The
  filter's overall brightness and the copy's gamma are kept, and 1x stays exact.
  `redshell_boot` keeps the filter unless given `--no-copy-filter`.
* `--fps uncapped|native|N` sets the presented frame rate. `uncapped` (the default)
  presents as fast as the GPU allows, `N` targets N frames per second on an even
  schedule (also below the game's own rate), and `native` shows only the game's own
  frames. With interpolation, 3D objects and the camera move smoothly
  between the last two game frames, one game frame behind, while 2D layouts and the
  HUD stay as drawn. The presentation cap leaves game and audio timing unchanged.
* `--measure-from N` reports presented FPS and game frames per second from VI
  retrace N until exit. Choose N earlier than `--frames` when using both.
  The full-session average is printed separately.
* `--no-interpolate` turns interpolation off, the same as `--fps native`, wherever it
  appears among the options.
* `--60hz` (default) or `--50hz` picks the console's PAL60 setting, and
  `--widescreen` (default) or `--4:3` its aspect ratio setting.
* `--aspect auto|4:3|16:9` sets the window's picture shape. `auto` follows the
  console setting.
* Frames present without tearing and without waiting for the display (mailbox,
  also `--tear-free`). `--vsync` waits for the display (FIFO) and
  `--allow-tearing` presents at once even mid-scanout (immediate). A driver that
  lacks the chosen mode falls back to the nearest one it offers.
* `--keyboard-player 1-4|none` picks the player the keyboard drives (default 1).
* `--size WxH`, `--frames N`, `--unlocked` (no real-time pacing, no interpolation)
  and `--mute` (no audio device).

### Headless player

`redshell_boot` also takes `--frames N`, `--render`, `--watchdog SECONDS`,
`--trace` and `--dump-wav PATH.wav`, which writes the mixed audio as a 32 kHz
stereo WAV file. Its defaults are `--msaa 1`, `--af 1` and the copy filter on.
Use `--af 1-16`, `--msaa 1|2|4` and `--no-copy-filter` to turn on the player's
enhancements. Its summary reports voices running, started and ended, and peak
and RMS levels.
It renders at 1x in PAL 50 Hz 4:3 mode unless given `--scale 1-4`, `--60hz` or
`--widescreen`, and `--interpolated-shot FRAME:PATH.png` saves an interpolated
frame halfway between the last two game frames shown at FRAME.

For comparisons, use `--wii-seconds N` to start the virtual clock at a fixed
number of seconds after January 1, 2000 UTC. The clock advances as usual.
The default uses the host clock at boot. Start each run from a separate
copy of the same test save and use identical inputs and renderer settings.

### Comparing two recordings

Use `--render --frame-hashes video.tsv --dump-wav test.wav` on each headless
run. The TSV records the retrace number, width, height and SHA-256 of the
displayed RGBA8 pixels before interpolation. A row with zero dimensions and
`-` means the first display copy has yet to arrive. Reading back every frame
waits for the GPU, so leave this option off when measuring performance.

This example compares the PAL player with the corresponding
[recovered build](../tools/DECOMPILATION.md#build-and-play-recovered-c).
Run it from the repository root after building both. Each recording uses
a fresh directory and a new save.

```sh
set -eu
unset REDSHELL_KEYS_BIN REDSHELL_NET_TRACE
root=$PWD
runs=$(mktemp -d "$root/build/check.XXXXXX")
record_run() (
    mkdir "$runs/$1"
    cd "$runs/$1"
    "$root/$2/redshell_boot" --extracted "$root/build/extracted" \
        --generated "$root/$3" --nand-dir nand --render --60hz --widescreen \
        --wii-seconds 850000000 --frames 453 --press 185-192:A --press 450-455:A \
        --frame-hashes video.tsv --dump-wav test.wav >run.log 2>&1
)
record_run reference build/cmake build/generated
record_run candidate build/native/pal/cmake build/native/pal/src
python3 -B tools/compare_output.py "$runs/reference" "$runs/candidate" --frames 453
```

The [comparison tool](../tools/compare_output.py) requires consecutive
retraces starting at one, the requested total and a nonempty stereo WAV
from each run. It checks the 32 kHz, 16-bit PCM headers and every sample.
It reports video and audio separately and exits with an error for any
difference or malformed recording. If two runs differ, repeat the reference
on the same driver to check whether its output is stable.

## Build inputs

The [quick start](../README.md#quick-start) lists the Linux dependencies and
both symbol maps. Install shaderc with its pkg-config metadata or use the
Vulkan SDK's `shaderc_combined`. GoogleTest is required for the default build.
Pass `-DREDSHELL_BUILD_TESTS=OFF` to CMake to build without tests.

* **Common key.** `inspect` and `extract` check `--common-key FILE` first,
  then `REDSHELL_COMMON_KEY` (32 hex characters), then
  `keys/wii-common-key.bin`. A file can hold 16 raw bytes or 32 hex
  characters. A wrong key triggers an error. See the [key notes](../keys/README.md).
* **Disc.** To verify the disc ID before extraction, run
  `./target/release/redshell inspect "/path/to/RMCP01.iso"`. A playable
  build needs the complete extraction, including the filesystem.
* **Symbols.** The public [doldecomp/mkw](https://github.com/doldecomp/mkw)
  symbol maps are available under [CC0](https://github.com/doldecomp/mkw/blob/main/LICENSE).
  The lifter can emit C++ without them. Booting requires names for the
  [runtime imports](../runtime/hle/imports.txt). Use the plain text files,
  including the `module/` map for `StaticR.rel`.
* **Generated files.** Keep each player's generated directory with its
  matching executable. Repeat the lift and CMake build after changing
  the input files. Keep the disc, mod, keys and generated outputs private.

## Testing and headless boot

After building PAL, run the Rust and C++ tests. Substitute `build/cmake-rr`
for the mod build.

```sh
cargo test
ctest --test-dir build/cmake --output-on-failure
python3 -B -m unittest discover -s tools
```

To run the PAL player directly with its own save directory, use

```sh
./build/cmake/redshell_play --extracted build/extracted \
    --generated build/generated --nand-dir build/nand
```

For an offscreen smoke test, this script presses A at three points, saves
screenshots and writes mixed audio to a WAV file. Existing saves can change
which menus appear. Omit `--render` and screenshot options to boot without
rendering.

```sh
./build/cmake/redshell_boot --extracted build/extracted --generated build/generated \
    --nand-dir build/nand --render --frames 1500 \
    --press 150-155:A --press 400-401:A --press 1050-1053:A \
    --screenshot 100:build/shot_strap.png \
    --screenshot 1000:build/shot_title.png \
    --screenshot 1400:build/shot_menu.png \
    --dump-wav build/audio.wav
```

## Disc regions

The lifter compares the game ID in `sys/boot.bin` with the layouts of `main.dol`
and `StaticR.rel`. It selects the load addresses and Kamek binary for PAL
(`RMCP01`), USA (`RMCE01`), Japan (`RMCJ01`) or Korea (`RMCK01`). Only PAL has
been tested with a retail disc. Use a separate generated directory, CMake build
and NAND per region. The runtime checks the DOL layout at boot.

Use the region's own symbols or the full [PAL symbol files](../README.md#quick-start). The
lifter recognizes the PAL files by `IOS_Open` and `_prolog` respectively and
translates functions in known [MKW-SP address ranges](https://github.com/mkw-sp/mkw-sp/blob/d2511168/port.py).
It omits functions that cross a gap. Partial symbol files without those markers
must already match the target. The second entry to `IOS_Open` follows the resolved
function. The `--region pal|usa|japan|korea` override is for known custom layouts.

Retro WFC requires a payload for the same game code as the disc. Only PAL has a
verified Pulsar heap placement. For other regions the lifter reports the heap
pointer to use with `--kamek-heap`. If the boot diagnostic reports a different
allocation, lift again with that `--kamek-base` and the same heap pointer.

## Other hosts

* Windows x64 builds with MinGW-w64, Ninja and the [build dependencies](../README.md#quick-start).
  Use `g++` in place of `clang++` in a MinGW environment. The memory mappings
  require Windows 10 version 1803 or newer. The cross-build ran under Wine.
  Native Windows still needs testing. CMake rejects MSVC's `cl.exe`.
* The experimental macOS backend uses POSIX shared memory, x86-64 or arm64
  fibers and Vulkan through MoltenVK. Use Apple Clang and the Vulkan SDK.
  The fiber assembly cross-compiles for both architectures. The full macOS
  build and renderer still need a Mac.

## Local decompilation

[Build a second native player](../tools/DECOMPILATION.md#build-and-play-recovered-c)
to run recovered functions alongside the original generated code. Its
`src/index.tsv` lists the recovery method, symbol and C++ lines for every
entry. Use `--overrides` at build time for trusted local C++ replacements.

[Export a linked image for REA or generate C listings](../tools/DECOMPILATION.md)
from the same inputs as your native build. The local index maps decompiled
functions to the generated C++ by module, address, symbol and line number.
The playable build uses the generated C++ shards. The C listings contain inferred
types and control flow for inspection. Recovering a body for each discovered
entry leaves open questions about signatures, indirect calls and register
effects. See the [verification record](../PROGRESS.md).

## Architecture

```
crates/
  redshell-disc/     Wii ISO parsing, partition decryption, FST, Yaz0
  redshell-ppc/      DOL/REL/Kamek loading, Broadway decoder, analysis, C++20 generator
  redshell-cli/      redshell commands for inspect, extract, lift and export-elf
runtime/
  include/redshell/  guest CPU context, memory, dispatch, VFS, Riivolution, Vulkan host
  src/               runtime core, loader, SDL3 input
  src/hle/           clean-room OS and device HLE (threads, DVD, NAND, IOS, VI, AX, input)
  src/gx/            GX command processor, transform, textures, TEV shader, Vulkan renderer
  hle/imports.txt    guest functions replaced by HLE handlers
  tests/             GoogleTest suites
  tools/             redshell_boot, redshell_play, redshell_guest_check, redshell_vk_smoke
tools/               native launcher and local analysis tools
assets/              project artwork
keys/                your Wii common key goes here (gitignored)
```

* **Lifter (Rust).** Loads `main.dol`, links `StaticR.rel` at its load address and
  applies its relocations. It identifies functions and switch tables, then emits
  one C++ function per discovered guest function with the disassembly in comments.
  Guaranteed tail calls handle jumps across function boundaries.
* **HLE boundary.** Functions listed in `runtime/hle/imports.txt` become
  trampolines into runtime handlers. The lifted original stays available, so a
  handler can watch a call and still run the game's own code.
* **Kernel.** Each guest thread runs on a host fiber. Threads switch only inside
  OS calls, following the Wii's priority rules, and virtual time jumps ahead when
  every thread is waiting.
* **Devices.** DVD reads come from the extracted disc, NAND is a sandboxed folder,
  and VI follows the selected PAL or NTSC timing.
* **Graphics.** The game's own GX code writes real command packets to the
  write-gather pipe. The runtime decodes them, transforms vertices, decodes
  textures and runs the TEV stages in a Vulkan uber-shader. EFB copies become GPU
  textures or the displayed frame. Every render target is scaled by `--scale`, while
  the GX state keeps its native 640x528 coordinates.
* **Frame interpolation.** Each game frame's draws are recorded. Between two game
  frames, draws are paired by their state and geometry, their model-view matrices
  are blended (rotation by slerp, scale and translation linearly) and the vertex
  shader moves the newer frame's vertices to the blended pose. Repeated objects that
  share a model (a row of item boxes) pair with the copy nearest to where they were,
  after the camera's own motion, so a box culled or drawn in another order does not
  blend into its neighbor. When a group stays the same size and no copy stands where
  another was, runs that move alike in draw order (the wheels of each kart) pair in
  that order. Groups of more than 64 copies pair in draw order only. Orthographic
  draws stay as recorded, and camera cuts or teleports snap to the newest frame.
  When a game draws over what an earlier frame left
  in the EFB beyond its starting clear, the next frames keep a snapshot of their
  starting EFB, so replays begin from the same picture (the summary counts these
  preserved starts). Replays draw into an EFB of their own, so they
  can be presented between the guest's GX commands while it emulates the next frame,
  within the time the emulation leaves of each retrace (not with `--vsync`, whose
  presents wait for the display).
* **Audio.** The game's own AX library builds its voice list every 3 ms. The
  runtime emulates the DSP. It decodes ADPCM, PCM16 and PCM8 voices, resamples
  them, applies envelopes, low-pass and biquad filters and the aux effect buses,
  then folds surround or rear channels into stereo and applies the master volume.
  The four 6 kHz Wii Remote buses go to guest memory. Streamed speaker ADPCM is
  decoded once and mixed into the 32 kHz stereo output for SDL3 or WAV.
* **Input.** SDL3 keyboard and gamepad events, or `--press` scripts, feed up to four
  local players. Player N has a GameCube controller in port N-1 and/or a Wii Remote on
  channel N-1 with its emulated player LED lit. Other ports report no controller.

## Known limitations

* **Online play.** Sign-in has been demonstrated. Local peer tests cover socket
  behavior. Public matchmaking and a completed Retro WFC race remain unverified.
* **Audio.** Remote speakers share the host stereo mix. Surround downmix and remote
  resampling are approximations, and loud scenes can still clip.
* **EFB copies.** CPU reads require `--efb-readback`. The default GPU path avoids
  waiting for each copy.
* **Floating point.** Reciprocal estimates use published hardware measurements.
  Single-precision stores truncate. The tests check result bits and edge cases.
  Hardware exception flags and direct console comparisons remain incomplete.
* **GPU timing.** Draw-done and draw-sync interrupts fire as soon
  as the game asks for them.
* **Interpolation moves positions only.** Lighting, texture coordinate matrices and
  effects built from EFB copies come from the newest frame. Draws using more than 10
  position matrices are drawn as recorded.
* **Interpolation startup.** A frame that reads outside the last display clear
  can only be replayed once its starting EFB has been saved. The first such
  frame can appear at the native rate.
* **Race starts can be CPU-bound.** An earlier 50 Hz test recorded about
  13,000 small draws per game frame, taking 13 to 27 ms against a 20 ms
  budget. The countdown and first seconds can leave little time for
  interpolation. See the [PAL60 measurements](#measuring-performance).

## Legal and clean-room notice

RedShell is an independent project and is not affiliated with or endorsed by
Nintendo. No game binaries, assets, generated game code or console keys are
included in this repository. To use it you must supply your own legally obtained
disc image and the Wii common key from your own console. The runtime is based
on public documentation and observed behavior. No leaked or proprietary SDK
source was used.
