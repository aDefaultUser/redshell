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
clean-room code and draws the game's GX graphics with Vulkan. Today it boots to the
title screen and main menu, in a window or headlessly, with keyboard or gamepad input.

This repository contains no game code, assets or console keys. Everything built
from your disc lands in `build/`, which is gitignored.

## Status

| Stage | What it covers | State |
|---|---|---|
| 1. Lifter | Disc decryption and extraction, DOL/REL loading and relocation, full Broadway decoder, C++20 code generator | Done |
| 2. Headless boot | Cooperative OS kernel, DVD, NAND, IOS, VI and AX HLE; boots from `__start` into the game's scene loop | Done |
| 3. Vulkan GX renderer and input | GX command processor, TEV uber-shader, EFB copies, textures; SDL3 keyboard, gamepad and scripted input | Done |
| 4. Audio and races | AX audio mixing to SDL3, testing 3D races, Retro Rewind support | Next |

Stage 3 renders the strap screen, the 50 Hz notice, save creation (`rksys.dat`),
the title screen and the main menu correctly, both offscreen and in a paced
1280x720 window.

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
       --screenshot 1400:build/shot_menu.png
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

`redshell_play` also takes `--size WxH`, `--aspect 4:3|16:9`, `--frames N`,
`--vsync` and `--unlocked` (no real-time pacing). `redshell_boot` also takes
`--frames N`, `--render`, `--watchdog SECONDS` and `--trace`.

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
  textures or the displayed frame.
* **Input.** SDL3 keyboard and gamepad events, or `--press` scripts, feed a
  GameCube controller in port 0 and a Wii Remote on channel 0.

## Known limitations

* **Audio is silent.** AX runs and calls the game back on time, but nothing is
  mixed or played yet.
* **3D races are untested.** Menus render correctly. Culling winding, fog,
  indirect texturing and other in-race effects still need checking.
* **EFB copies stay on the GPU.** Textures made with `GXCopyTex` are sampled
  directly but never written back to guest RAM, so CPU reads of them see stale data.
* **`frsqrte` and `fres` are not yet bit-exact.** They follow Broadway's estimate
  tables closely and are deterministic, but have not been verified against real
  hardware.
* **Single-precision stores** round with the host mode instead of truncating like
  Broadway.
* **The GPU finishes instantly.** Draw-done and draw-sync interrupts fire as soon
  as the game asks for them.
* **Linux only.** The memory model relies on `mmap` and `memfd_create`.

## Legal and clean-room notice

RedShell is an independent project and is not affiliated with or endorsed by
Nintendo. No game binaries, assets, generated game code or console keys are
included in this repository. To use it you must supply your own legally obtained
disc image and the Wii common key from your own console. The runtime is written
from public documentation and observed behavior, not from leaked or proprietary
SDK source.
