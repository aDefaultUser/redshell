<p align="center">
  <img src="assets/redshell.png" alt="RedShell logo" width="180" />
</p>

<h1 align="center">RedShell</h1>

<p align="center">
  A clean-room static recompilation of Mario Kart Wii (PAL <code>RMCP01</code>) to native C++20 and Vulkan.
</p>

<p align="center">
  <img alt="Language: Rust + C++20" src="https://img.shields.io/badge/lifter-Rust-orange" />
  <img alt="Runtime: C++20" src="https://img.shields.io/badge/runtime-C%2B%2B20-blue" />
  <img alt="Graphics: Vulkan" src="https://img.shields.io/badge/graphics-Vulkan-red" />
  <img alt="Platform: Linux" src="https://img.shields.io/badge/platform-Linux-lightgrey" />
</p>

RedShell reads your own Mario Kart Wii disc, translates every PowerPC instruction
in `main.dol` and `StaticR.rel` into readable C++20, and links it against a small
native runtime. The runtime replaces the Wii's operating system and hardware with
clean-room code, draws the game's GX graphics with Vulkan and mixes its AX audio
through SDL3. Today it runs from the title screen through the menus into a race, in a
window or headlessly, with keyboard or gamepad input.

This repository contains no game code, assets or console keys. Everything built
from your disc lands in `build/`, which is gitignored.

## Status

| Stage | What it covers | State |
|---|---|---|
| 1. Lifter | Disc decryption and extraction, DOL/REL loading and relocation, full Broadway decoder, C++20 code generator | Done |
| 2. Headless boot | Cooperative OS kernel, DVD, NAND, IOS, VI and AX HLE; boots from `__start` into the game's scene loop | Done |
| 3. Vulkan GX renderer and input | GX command processor, TEV uber-shader, EFB copies, textures; SDL3 keyboard, gamepad and scripted input | Done |
| 4. Audio and races | AX audio mixing to SDL3, 3D races, Retro Rewind support | In progress |

Stage 3 renders the strap screen, the 50 Hz notice, save creation (`rksys.dat`),
the title screen and the main menu correctly, both offscreen and in a paced
1280x720 window. Stage 4 so far adds character and vehicle select, races with
depth of field, bloom and fog, and a software AX mixer that plays the game's
music and sound effects at 32 kHz. `redshell_play` renders at 3x the native
resolution in 60 Hz widescreen mode with 2x MSAA, 16x anisotropic filtering and a
sharp (unblurred) display copy, and presents as many frames as the GPU allows by
interpolating 3D motion between the game's frames. The window title shows the presented
frame rate, the game's own rate and speed, and the scale, for example
`RedShell | MarioKartWii | 240.0 FPS (60.0 Hz, 100%) | 3x`.

## Quick start

1. **Install the requirements.** Rust (stable) with Cargo, CMake 3.25 or newer,
   Ninja, Clang with C++20, and the system packages for SDL3, the Vulkan loader
   and headers, shaderc, zlib and GoogleTest. Linux only for now.

2. **Provide the Wii common key.** It is not included. Put it in
   `keys/wii-common-key.bin` (16 raw bytes or 32 hex characters), or set
   `REDSHELL_COMMON_KEY=<hex>`, or pass `--common-key <file>`. A wrong key is
   detected and reported.

3. **Build the Rust tools.**

   ```sh
   cargo build --release
   cargo test
   ```

4. **Inspect, extract and lift your disc.** The decomp symbols are optional for
   lifting but needed to boot. They come from doldecomp/mkw
   (`config/RMCP01/symbols.txt` and `module/symbols.txt`, CC0).

   ```sh
   ./target/release/redshell inspect /path/to/RMCP01.iso
   ./target/release/redshell extract /path/to/RMCP01.iso --out build/extracted
   ./target/release/redshell lift build/extracted --out build/generated \
       --symbols build/symbols/symbols.txt --rel-symbols build/symbols/rel_symbols.txt \
       --hle runtime/hle/imports.txt
   ```

5. **Build the C++20 / Vulkan runtime and run its tests.**

   ```sh
   cmake -S . -B build/cmake -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
         -DCMAKE_BUILD_TYPE=Release -DREDSHELL_GENERATED_DIR=$PWD/build/generated
   ninja -C build/cmake
   ctest --test-dir build/cmake
   ```

6. **Play in a window.** Close the window to quit.

   ```sh
   ./build/cmake/redshell_play --extracted build/extracted \
       --generated build/generated --nand-dir build/nand
   ```

7. **Or test headlessly.** This renders offscreen, presses through the menus with a
   script and saves screenshots.

   ```sh
   ./build/cmake/redshell_boot --extracted build/extracted --generated build/generated \
       --nand-dir build/nand --render --frames 1500 \
       --press 150-155:A --press 400-401:A --press 1050-1053:A \
       --screenshot 100:build/shot_strap.png \
       --screenshot 1000:build/shot_title.png \
       --screenshot 1400:build/shot_menu.png \
       --dump-wav build/audio.wav
   ```

### Useful options

Both `redshell_play` and `redshell_boot` accept:

* `--controller gc|wiimote|both` picks the emulated controller (default `gc`).
* `--press FIRST-LAST:BUTTON[+BUTTON...]` holds buttons over a range of frames.
  Buttons are `A B X Y Start Minus Home Up Down Left Right L R Z 1 2 C`, and `+`
  on its own means Start / plus.
* `--screenshot FRAME:PATH.png` saves the displayed frame.
* `--mod-dir DIR` overlays files on top of the disc.
* `--nand-dir DIR` holds the NAND sandbox where saves are written.

`redshell_play` also takes:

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
  `redshell_boot`; clamped to the device's limit, and 1 turns it off).
* `--copy-filter` keeps the display copy's vertical filter above 1x. MKW programs the
  deflicker blur meant for interlaced TVs (taps 7 7 12 12 12 7 7), which only softens
  a scaled picture, so by default its taps are folded into the center line. The
  filter's overall brightness and the copy's gamma are kept, and 1x stays exact.
  `redshell_boot` is the other way round: it keeps the filter unless given
  `--no-copy-filter`.
* `--fps uncapped|native|N` sets the presented frame rate. `uncapped` (the default)
  presents as fast as the GPU allows, `N` presents N frames per second on an even
  schedule (also below the game's own rate), and `native` shows only the game's own
  frames. Presented frames are interpolated: 3D objects and the camera move smoothly
  between the last two game frames, one game frame behind, while 2D layouts and the
  HUD stay as drawn. The game itself and its audio always run at the console's rate.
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
* `--size WxH`, `--frames N`, `--unlocked` (no real-time pacing, no interpolation)
  and `--mute` (no audio device).

`redshell_boot` also takes `--frames N`, `--render`, `--watchdog SECONDS`,
`--trace` and `--dump-wav PATH.wav`, which writes the mixed audio as a 32 kHz
stereo WAV file. Its frames match the console's by default (`--msaa 1`, `--af 1`
and the copy filter kept); `--af 1-16`, `--msaa 1|2|4` and `--no-copy-filter` turn
on `redshell_play`'s enhancements. Its
summary reports voices running, started and ended, and peak and RMS levels.
It renders at 1x in PAL 50 Hz 4:3 mode unless given `--scale 1-4`, `--60hz` or
`--widescreen`, and `--interpolated-shot FRAME:PATH.png` saves an interpolated
frame halfway between the last two game frames shown at FRAME.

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

The GameCube controller is the default and is enough to reach the menus. With
`--controller wiimote` the remote is held sideways, so the d-pad follows the screen.

## Architecture

```
crates/
  redshell-disc/     Wii ISO parsing, partition decryption, FST, Yaz0
  redshell-ppc/      DOL/REL loading, Broadway decoder, analysis, C++20 generator
  redshell-cli/      the `redshell` binary: inspect, extract, lift
runtime/
  include/redshell/  guest CPU context, memory, dispatch, VFS, Vulkan host
  src/               runtime core, loader, SDL3 input
  src/hle/           clean-room OS and device HLE (threads, DVD, NAND, IOS, VI, AX, input)
  src/gx/            GX command processor, transform, textures, TEV shader, Vulkan renderer
  hle/imports.txt    guest functions replaced by HLE handlers
  tests/             GoogleTest suites
  tools/             redshell_boot, redshell_play, guest_check, vk_smoke
assets/              project artwork
keys/                your Wii common key goes here (gitignored)
```

* **Lifter (Rust).** Loads `main.dol`, links `StaticR.rel` at its real address and
  applies its relocations. It finds every function and switch table, then emits one
  C++ function per guest function with the original disassembly as a comment.
  Calls that leave a function become guaranteed tail calls, so the output is always
  correct even when a function is split.
* **HLE boundary.** Functions listed in `runtime/hle/imports.txt` become
  trampolines into runtime handlers. The lifted original stays available, so a
  handler can watch a call and still run the game's own code.
* **Kernel.** Each guest thread runs on a host fiber. Threads switch only inside
  OS calls, following the Wii's priority rules, and virtual time jumps ahead when
  every thread is waiting.
* **Devices.** DVD reads come from the extracted disc, NAND is a sandboxed folder,
  and VI produces retraces at the PAL rate.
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
  blend into its neighbor; when a group stays the same size and no copy stands where
  another was, runs that move alike in draw order (the wheels of each kart) pair in
  that order. Groups of more than 64 copies pair in draw order only. Orthographic draws stay as recorded, and camera cuts or
  teleports snap to the newest frame. Replays draw into an EFB of their own, so they
  can be presented between the guest's GX commands while it emulates the next frame,
  within the time the emulation leaves of each retrace (not with `--vsync`, whose
  presents wait for the display).
* **Audio.** The game's own AX library builds its voice list every 3 ms. The
  runtime plays the DSP's part: it decodes ADPCM, PCM16 and PCM8 voices, resamples
  them, applies envelopes, filters and the aux effect buses, and sends 96 stereo
  samples per frame to SDL3 or a WAV file.
* **Input.** SDL3 keyboard and gamepad events, or `--press` scripts, feed a
  GameCube controller in port 0 and a Wii Remote on channel 0.

## Known limitations

* **Audio is simplified.** Biquad filters, surround panning, the master volume
  and the Wii Remote speaker are not modeled, so loud race scenes can clip.
* **EFB copies stay on the GPU.** Textures made with `GXCopyTex` are sampled
  directly but never written back to guest RAM, so CPU reads of them see stale data.
* **`frsqrte` and `fres` are not yet bit-exact.** They follow Broadway's estimate
  tables closely and are deterministic, but have not been verified against real
  hardware.
* **Single-precision stores** round with the host mode instead of truncating like
  Broadway.
* **The GPU finishes instantly.** Draw-done and draw-sync interrupts fire as soon
  as the game asks for them.
* **Interpolation moves positions only.** Lighting, texture coordinate matrices and
  effects built from EFB copies come from the newest frame. Draws using more than 10
  position matrices are drawn as recorded.
* **Race starts are CPU-bound.** A race issues about 13,000 small draws per frame, and
  emulating and drawing one takes 13 to 27 ms of the 20 ms a 50 Hz frame has, so the
  countdown and the first seconds interpolate little. Over a Luigi Circuit race start on
  an RX 9070 XT, `redshell_play` presents about 205 FPS at 3x and 125 FPS at 4x with the
  default settings (up from 76 and 57 before presenting during emulation and cheaper
  EFB rewrites), at full game speed and without dropped audio.
* **Linux only.** The memory model relies on `mmap` and `memfd_create`.

## Legal and clean-room notice

RedShell is an independent project and is not affiliated with or endorsed by
Nintendo. No game binaries, assets, generated game code or console keys are
included in this repository. To use it you must supply your own legally obtained
disc image and the Wii common key from your own console. The runtime is written
from public documentation and observed behavior, not from leaked or proprietary
SDK source.
