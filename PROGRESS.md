# RedShell progress

This file tracks what RedShell can do today, what has been tested and what is left.
Checked items are built and covered by the test suites or by runs of the real game.
See the [README](README.md) for how to build and run it.

| Stage | Focus | Status | Items |
|---|---|---|---|
| 1 | Lifter | Done | `██████████` 6/6 |
| 2 | Headless boot | Done | `██████████` 6/6 |
| 3 | Vulkan GX renderer and input | Done | `██████████` 6/6 |
| 4 | Audio, movies and races | Done | `██████████` 6/6 |
| 5 | High-res rendering and frame interpolation | Done | `██████████` 6/6 |
| 6 | Retro Rewind and Retro WFC | Done | `██████████` 8/8 |
| 7 | Multiplayer, accuracy and portability | In progress | `██████░░░░` 5/9 |

## Stage 1: Lifter

- [x] Wii disc parsing and partition decryption with the common key, with wrong keys detected
- [x] FST extraction and Yaz0 decompression
- [x] `main.dol` loading, and `StaticR.rel` linked at its real address with its relocations applied
- [x] Full Broadway decoder, including paired-single and quantized load/store instructions
- [x] Function and switch table discovery, with decomp symbols applied when given
- [x] C++20 code generator: one function per guest function, the original disassembly as comments, and guaranteed tail calls for calls that leave a function

## Stage 2: Headless boot

- [x] Guest memory model with MEM1 and MEM2 mappings, and a dispatch table for lifted code
- [x] Cooperative OS kernel: guest threads on host fibers, Wii priority rules, alarms, mutexes and message queues, and virtual time that skips ahead when every thread waits
- [x] HLE boundary: imported functions become trampolines while the lifted original stays callable
- [x] DVD reads from the extracted disc, and a sandboxed NAND folder with `rksys.dat` saves
- [x] IOS, VI retrace and AX HLE
- [x] `redshell_boot` boots `RMCP01` from `__start` into the game's scene loop, with hang and deadlock detection

## Stage 3: Vulkan GX renderer and input

- [x] GX command processor fed by the game's own write-gather pipe packets
- [x] Vertex transform, lighting and texture coordinate generation (XF)
- [x] TEV stages in a Vulkan uber-shader
- [x] Texture decoding for the GX formats, with TLUTs
- [x] EFB copies to GPU textures and to the displayed frame
- [x] SDL3 window with keyboard, gamepad and `--press` scripted input, feeding a GameCube controller and a Wii Remote

## Stage 4: Audio, movies and races

- [x] Software AX mixer: ADPCM, PCM16 and PCM8 voices, resampling, envelopes and the aux effect buses
- [x] Audio out through SDL3 at 32 kHz, or to a WAV file with `--dump-wav`
- [x] One-shot voices stop at their loop address, so the final lap music starts
- [x] THP movie playback through locked cache DMA, with movie audio through AI DMA
- [x] Character and vehicle select, and full 3D races
- [x] Race depth of field, bloom and fog

## Stage 5: High-res rendering and frame interpolation

- [x] Internal resolution from 1x to 4x of the 640x528 EFB, with GX state kept in native coordinates
- [x] PAL60 and 16:9 console settings, and a window aspect that follows them
- [x] MSAA (1x, 2x or 4x) with every EFB copy resolved from the multisampled EFB
- [x] Anisotropic filtering up to 16x, and a crisp display copy that folds the deflicker filter
- [x] Uncapped or fixed-rate presents with 3D motion interpolated between game frames
- [x] Interpolation hardening: item box and wheel pairing, replayed copies and clears, and presents during emulation that never wait for the GPU

## Stage 6: Retro Rewind and Retro WFC

- [x] Offline Kamek v2 lifting, with `Code.pul` placed at the PAL heap address Retro Rewind's integrity checks expect
- [x] Recognition of hand-written hooks that return through a rewritten LR or CTR, listed in `lift_report.txt`
- [x] Riivolution XML: memory patches at lift time, and file and folder patches as an FST/VFS overlay at run time
- [x] WWFC payload lifting, with the server's download checked against the lifted payload by size and SHA-256
- [x] `/dev/es` signing with the console key from `keys.bin`, and a stable console identity per NAND sandbox
- [x] Async IOS networking on host sockets, with Retro WFC sign-in
- [x] Wii Wheel steering from a gamepad's left stick through the emulated accelerometer, with the d-pad kept separate for tricks
- [x] Full-speed 60 Hz pacing, including while network requests are outstanding

## Stage 7: Multiplayer, accuracy and portability

- [ ] Verify public Retro WFC matchmaking. Local peers can exchange datagrams through the address reported by IOS. Tests cover disconnects, refused connections, truncated datagrams and timeouts.
- [ ] Complete a public Retro WFC race. No sessions in this test pass signed into a public server.
- [x] Preserve EFB color and depth outside the display clear so Retro Rewind can interpolate races, including split-screen.
- [x] Apply AX biquads, surround downmix and master volume. Mix up to four streamed Wii Remote speakers into stereo.
- [x] Write texture copies to guest memory with `--efb-readback`. Interpolated frames leave guest memory alone.
- [x] Support one to four local players. Scripted two-player and four-player Wii Remote races reached split-screen. Physical hotplug and controller LEDs still need a hardware check.
- [ ] Verify USA, Japanese and Korean retail discs. Synthetic tests cover region detection, disc mismatches, PAL symbol translation, console settings and payload selection. Non-PAL Pulsar heap placement is unverified.
- [ ] Verify native Windows and macOS builds. The x64 Windows build runs under Wine. Both macOS fiber implementations assemble for their target.
- [x] Use Broadway estimate tables for `frsqrte` and `fres`, truncate single stores and check exact result bits against test vectors. No new hardware captures were made.

## Local decompilation and native play

- [x] Export the linked PowerPC ELF for REA, including the mod's branch targets.
  REA resolved eight PAL and eleven Retro Rewind sample procedures.
- [x] Generate C listings and native C++ links for all 26,896 PAL entries and
  29,839 Retro Rewind entries. The mod build includes the patched base game,
  2,806 Kamek functions and 576 inferred hook labels. Both exports reproduced
  on a second run. See the [local guide](tools/DECOMPILATION.md).
- [x] Test the native launcher in local PAL and Retro Rewind races above
  100 presented FPS on average. The simulation remains near 60 Hz.
- [ ] Validate inferred function signatures and indirect branches. The PAL
  and Retro Rewind listings contain 519 and 731 indirect jump diagnostics
  respectively. Some cover indirect tail calls. A decompiled body alone
  does not establish equivalent behavior.

## Verified configurations

| Configuration | Settings and hardware | Result |
|---|---|---|
| Vanilla PAL `RMCP01` | 3x internal resolution, 2x MSAA, 16x AF, 60 Hz widescreen, uncapped interpolated presents | Menus, movies and races at full speed |
| Retro Rewind v6.13.5, offline | Same settings, `--controller both` | Boots, saves settings and races custom tracks at a native 60 FPS |
| Retro Rewind v6.13.5 with Retro WFC | Same settings, lifted `RMCPD00` payload, console `keys.bin` | Signs in to Retro WFC |
| PS5 DualSense as a Wii Wheel | `--controller wiimote` or `both` | Left stick steers in proportion, d-pad tricks stay separate |
| PAL Retro Rewind offline | 4,730 retraces with WAV capture and five interpolation samples | Race rendered, all five samples moved, 90.47 seconds of stereo audio |
| PAL Retro Rewind enhanced | 3x, 2x MSAA, 16x AF, widescreen, 60 Hz | All four sampled frames interpolated |
| PAL Retro Rewind readback | 2x, 2x MSAA, `--efb-readback` | 21 of 21 texture copies written to guest RAM |
| PAL Retro Rewind split-screen | Two scripted Wii Remotes on the WFC build offline and four on the standard mod build | Both reached an active race and interpolated |
| Linux native race starts | RX 9070 XT, 1280×720, 2×, 1× MSAA, 8× AF, 165 FPS cap, muted | 12 seconds each, 144.0 presented FPS on PAL and 155.3 on Retro Rewind. Each produced 59.91 game frames per second. |
| Linux automated tests | Cargo, Clippy and CTest with Vulkan validation | 98 Rust tests passed and 302 C++ tests passed in each of the vanilla, Retro Rewind and WFC builds |
| Windows x64 cross-build | MinGW-w64 under Wine | 297 tests passed. Three symlink tests and the Windows Vulkan validation test were skipped. The PAL mod reached an offline race with interpolation and 65 seconds of WAV audio. |
