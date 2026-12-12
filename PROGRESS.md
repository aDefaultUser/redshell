# RedShell progress and support

**PAL Mario Kart Wii (`RMCP01`) and Retro Rewind v6.13.5 run offline on Linux.**
Retro WFC sign-in succeeded in an earlier run. Public matchmaking and a completed
online race remain unverified. See the [README](README.md) for setup and controls.

## Support matrix

| Configuration | Status | Evidence and limits |
|---|---|---|
| PAL retail disc | Playable offline | Menus, movies, character and vehicle selection, and 3D races ran at full speed. |
| Retro Rewind on PAL | Playable offline | Booted with `--controller both`, saved settings and raced custom tracks. |
| Local multiplayer | Scripted races | Two Wii Remotes on the WFC build offline and four on the standard mod build reached split-screen races with interpolation. Input supports 1–4 players. Physical hotplug and player LEDs remain unverified. |
| Wii Wheel | Tested on DualSense | The left stick tilted the emulated accelerometer for proportional steering. D-pad tricks stayed separate. |
| Retro WFC | Sign-in only | Used the lifted PAL `RMCPD00` payload and console keys. [Local peer tests](runtime/tests/test_net.cpp) cover UDP exchange at the reported address, disconnects, refusals, truncation and timeouts. |
| USA, Japan and Korea | Synthetic tests only | Tests cover region detection, disc mismatches, PAL symbol translation, console settings and payload selection. Retail discs and Pulsar heap placement remain unverified outside PAL. |
| Windows x64 | Wine only | The MinGW-w64 build reached an offline PAL mod race with interpolation and 65 seconds of WAV audio. Native Windows remains untested. |
| macOS | Assembly only | The x86-64 and arm64 fibers cross-assembled. The full build and MoltenVK renderer still need testing on a Mac. |
| Standalone native player | Local tests only | A private C++20 player ran PAL and Retro Rewind from boot through a first Grand Prix race on Linux. See the [player results](#standalone-native-player). |

The PAL, offline mod and sign-in runs used 60 Hz widescreen, 3× internal
resolution, 2× MSAA, 16× anisotropic filtering and uncapped interpolation.

## Native frame rates

**Game Hz** measures simulation frames per second. **Presented FPS** counts
successful Vulkan presentations, including interpolated 3D motion. The extra
frames leave game and audio timing unchanged. The compositor and monitor
determine how many frames reach the screen.

The [native launcher](tools/play-native) defaults to a 165 FPS cap. These
measurements cover only the launcher builds, which run translated PowerPC
code on the Wii runtime. The [standalone player](#standalone-native-player)
has its own offscreen results. The Linux benchmarks used a Radeon RX 9070 XT, Vulkan mailbox mode, a 1280×720 window,
2× internal resolution, 1× MSAA and 8× anisotropic filtering.

| Sample | Cap | PAL presented FPS | PAL game Hz | Retro Rewind presented FPS | Retro Rewind game Hz |
|---|---:|---:|---:|---:|---:|
| Race start, audio processing, 13 s | 165 | 126.2 | 59.90 | 165.0 | 59.93 |
| Race start, muted, 12 s | 165 | 144.0 | 59.91 | 155.3 | 59.91 |
| Later in the race, muted, 20.9 s | 165 | 165.0 | 59.92 | 165.0 | 59.91 |
| Separate race start, audio processing, 13 s | 240 | 100.5 | 59.90 | 235.6 | 59.91 |
| Recovered C++ before register and tail call recovery, about 13 s | 165 | 115.4 | 60.54 | 164.9 | 59.91 |
| Recovered C++ with all passes and local replacements, 13 s | 165 | 82.6 | 59.92 | 164.4 | 59.93 |
| Optimized recovered builds with CPU affinity, 13 s | 165 | 150.4 | 59.91 | 164.0 | 59.91 |
| Optimized builds with 14 modules and CPU affinity, 13 s | 165 | 156.5 | 59.91 | 165.3 | 59.91 |
| Optimized builds with 18 modules and CPU affinity, 13 s | 165 | 157.3 | 59.91 | 165.4 | 59.90 |

Including boot, menus and loading, the original 165 FPS audio runs averaged **98.8 FPS
on PAL** and **123.5 FPS on Retro Rewind**. Both used SDL's dummy audio device
and reported zero dropped audio frames. Only the summary was retained for PAL
at the 240 FPS cap. Race starts can be CPU-bound. The scripted drivers hit
barriers, and these averages cover neither full laps nor minimum frame rates.

The recovered builds before CPU optimization averaged **83.5** and **115.5** presented FPS
across the whole sessions with zero audio frames dropped. The earlier
recovered runs dropped 5,184 and 1,440 frames on SDL's dummy audio device.
Race conditions and host load varied across runs. These samples do not
isolate the effect of recovery or establish a 100 FPS minimum.

The [optimized builds](docs/guide.md#profile-guided-optimization) averaged
**98.8 FPS on PAL** and **121.7 FPS on Retro Rewind** including boot and menus.
Both dropped zero audio frames. Training used scripted offline races. For the
timed runs, the process used the cores sharing the Ryzen 9 9950X3D's 96 MiB L3
cache. The PAL interval covered retraces 3,870 to 4,650 and the mod interval
covered 3,485 to 4,265.

The latest optimized [module builds](#native-gameplay-modules) averaged
**104.4 FPS on PAL** and **124.8 FPS on Retro Rewind** over the full scripted
sessions. Both used the same CPU affinity and dropped zero frames on the dummy
audio device. The race samples measured 2,048 presentations in 13.019 seconds
and 2,153 in 13.021 seconds. Timing over a short interval can slightly exceed
the cap.

Two additional PAL race samples used the same 165 FPS cap. Reducing the
recovered player's resolution and AF to 1× yielded 93.0 FPS. An earlier
profile-guided build at 2× with 8× AF averaged 101.1 FPS. Neither dropped
audio frames. These measurements combine changes to compilation and CPU placement.

## Native gameplay modules

Eighteen local C++20 modules build independently with Clang and GCC. They
cover parts of race setup and timing, player progress, checkpoints, kart
movement, AI, collisions, inventory, controls, camera setup and Retro Rewind.
The four newest modules cover opening input and timing, layout updates,
menu page transitions and parts of the race HUD.
The [standalone project](port/CMakeLists.txt) needs only the maintained
headers and tests. The [playable builds](tools/DECOMPILATION.md#standalone-gameplay-modules)
connect those functions to the remaining Wii code through adapters.

| Offline profile | PAL | Retro Rewind |
|---|---:|---:|
| Entries connected to modules | 126 | 162 |
| Connected entries called on the test route | 83 | 100 |
| Calls to those entries | 1,327,735 | 2,000,188 |
| All entries called on the test route | 8,238 | 8,939 |
| Total dispatch entries | 26,896 | 29,839 |

These counts measure entry points. Some call the same underlying function.
The offline profile did not exercise the seven controller adapters. The
module builds also use local replacements from the recovery work below.
Adding their counts together would count some functions twice.

- A separate executable replayed 1,284 PAL and 1,309 Retro Rewind session
  updates, including a demo restart, countdown and start in each. It checked
  31,116 hop updates and 31,116 boost updates for twelve karts. Other systems
  still supply readiness, player input and changes between physics updates.
- The player update matched 1,048,576 synthetic frames per version. The
  checkpoint tests passed 65,536 cases per version. Tests stubbed other
  systems such as course queries and end-of-lap callbacks. Native CPU
  optimization can change which NaN payload the reference returns when both
  operands are NaNs. Native-target player comparisons used finite inputs.
- Each edition passed 180,224 menu page comparisons covering 22 routines.
  These checks compare state and callback arguments. The layout and HUD tests
  also use stand-ins for external systems.

**Remaining work.** The game still needs generated functions, guest dispatch,
the Wii memory model and runtime services. The module replay has no
renderer, audio or playable game loop. A complete port must also own those
systems and the interactions between them. In the module builds, 12,915 PAL
and 14,429 Retro Rewind entries still use their original lifted bodies.
Many other entries still access the Wii memory model through generated code
or adapters. The module counts do not measure percentage completion.

## Standalone native player

A separate local C++20 player runs from boot through a first Grand Prix race
in both editions. It reads only the supplied disc and mod files, runs no
translated code and reads no reference recordings. The race has eleven
moving CPU opponents, kart contacts, the course and its objects, racers and
the HUD. This player does not use the module replay above. The public
launcher still depends on static recompilation.

These results come from a frozen build of December 12, 2026 on Linux. It
rendered offscreen through Mesa Zink on RADV with a Radeon RX 9070 XT and
used SDL's dummy audio device. They do not establish a full decompilation
or parity with the original game.

- **Courses.** All 32 PAL and 362 Retro Rewind course selections reached
  racing with sampled draws. The Retro Rewind selections include 316 base
  tracks and 46 variants. These checks did not complete 394 races. The
  loader flagged some racer light types and light sets as unverified.
- **Driven races.** An external test driver sent pad inputs through the
  simulation on each of the eight first-cup courses with CPU traffic. Analog
  and digital controls each finished six courses. On the other two PAL
  courses the kart missed a jump and fell below the track. Each course ran
  on its own, so this was not a continuous cup. Every drive repeated
  identically from its recorded inputs.
- **Build comparison.** The first course's digital inputs were replayed
  through the player from boot to the finish. This produced 11,216 PAL and
  12,186 Retro Rewind display hashes plus stereo WAV files. Clang Release,
  GCC Release and a Clang build with AddressSanitizer and
  UndefinedBehaviorSanitizer produced identical outputs. Leak checking was
  off. The GCC build ran in isolation without game executables, network
  access, saves, traces or sources. This compares the builds with each other.
- **Frame pacing.** Five-second samples of 300 game ticks during racing
  measured 165.03 offscreen presentations per second at the 165 FPS cap in
  both editions. At the 240 FPS cap PAL measured 240.14 and Retro Rewind
  240.15. The simulation ran at 59.94 Hz with interpolation and missed no
  presentation slots. These samples do not measure a physical monitor.

## Display and audio comparisons

The reference for these tests is RedShell's unmodified local lift of each
edition. The tests measure changes from that reference. They cannot establish
equivalence to a retail console.

**Standalone menus.** A separate C++20 program reads the supplied English
archives, draws the original artwork, layouts, fonts and movies and handles
menu input. It runs no translated code and reads no reference recordings.
Release builds with Clang and GCC each matched all 1,580 fixed-clock display
retraces per edition at 608×456 widescreen with Mesa Zink on a Radeon
RX 9070 XT. The route runs from the opening and title through engine class
selection. PAL creates a fresh Guest profile and passes its confirmation,
saved message and notice. Retro Rewind starts from a saved profile. Both
continue through the top menu, Single Player, Grand Prix and the class
movies. Fresh profiles exist only for the session. Offline input and the
Options and license settings pages were also verified in both editions.
Other languages and aspect ratios remain unverified.

The standalone audio code decodes music, streams and menu cues from the
original sound data. Clang, GCC and a sanitizer build matched every sample on
98 schedules totaling 47,788,992 stereo frames. These cover the opening,
title, license creation and selection, settings, records, Single Player and
the first Grand Prix and Time Trials confirmations. The checks use trigger
times and mixer start offsets measured on those routes. Arbitrary loader
delays, live device timing and later menus remain unverified.

**Isolated course checks.** A standalone loader opened all 394 supplied
Grand Prix selections across both editions. A track and sky renderer matched five
frames per edition exactly under Zink over RADV. These frames contain only
the track and sky, without karts, racers, objects, effects or the HUD. They
are not race screenshots.

**Standalone player routes.** An earlier build of the
[standalone player](#standalone-native-player) ran 28 scripted routes
against the reference. Sixteen matched exactly in both video and audio.
The others differ later in their runs, including vehicle previews, the
course flyover and live racing. Both Time Trials routes stopped in the
menus, before entering a race.

**Playable builds.** The [headless comparison](docs/guide.md#comparing-two-recordings)
checks every retrace and every mixed stereo sample frame. The offline scripts
run from boot through the start of a race at 1× resolution with a fixed clock.
Three initial retraces in each recording have no display yet.

| Edition | Retraces | Regular module build, differing retraces | Optimized module build, differing retraces | Stereo frames matched in both |
|---|---:|---:|---:|---:|
| PAL | 4,650 | 0 | 0 | 2,371,392 |
| Retro Rewind | 4,265 | 6 | 8 | 2,164,224 |

The three sampled PNGs matched in every run. The full comparison failed for
both Retro Rewind builds, first at retraces 3,797 and 3,838 respectively.
Five additional runs of the same reference executable through retrace 3,911
also varied. Two frames differed across those repeats, affecting 203 and 57
pixels with a maximum channel difference of two. The cause remains unresolved.
The comparison applies no tolerance.

In separate instrumented Retro Rewind runs, all three builds produced
identical hashes for the CPU-side draw data across 4,246 display copies.
Those checks covered vertices, uniforms, pipeline settings, texture bindings
and uploads, and copy commands. They did not cover GPU-resident texture
contents, final command buffers or driver execution. Some final display
hashes still differed.

## Code recovery

**Both [recovered players](tools/DECOMPILATION.md#build-and-play-recovered-c)
run offline.** The native executables still rely on generated C++ and the
Wii register and memory model. The table counts dispatch entries once per
build. Functions shared by PAL and the mod appear in both columns.

| Code that runs | PAL automatic | Retro automatic | PAL with local replacements | Retro with local replacements |
|---|---:|---:|---:|---:|
| Handwritten C++ | 0 | 0 | 303 | 400 |
| Integer helpers with ordinary arguments | 3,047 | 3,260 | 3,026 | 3,236 |
| Integer expressions with CPU flags | 41 | 48 | 37 | 44 |
| Tail call argument calculations | 1,005 | 1,222 | 1,005 | 1,221 |
| Register saves and restores | 34 | 34 | 34 | 34 |
| Structured branches and loops | 9,387 | 10,346 | 9,226 | 10,125 |
| Original lifted C++ | 13,060 | 14,607 | 12,943 | 14,457 |
| Host handlers | 322 | 322 | 322 | 322 |
| **Total** | **26,896** | **29,839** | **26,896** | **29,839** |

The public tools reproduce the automatic columns from local inputs. The
other columns include 299 shared replacements, four PAL-specific versions
and 101 mod-specific versions. Handwritten bodies take precedence over
automatic recovery. All game-derived sources and test captures stay local.

### Verification

- All 45 local comparison suites passed. The integer helpers passed 181,632
  trials, tail call preparations passed 48,768 and the register routines
  passed 34,816 per build. Candidates with floating-point NaN differences
  were left out.
- A separate 2,884 checks passed against the linked players. These cover
  course selection, HUD player IDs and two mod hooks. The asynchronous
  resource loader was stubbed for that comparison.
- Fixed-clock headless runs compared the automatic, locally extended and
  profile-guided players with their unmodified lifts.
  The PAL session ran for 4,650 retraces and the mod for 4,265. The test used
  `--wii-seconds 850000000`, identical inputs and copies of each test save.
  Each pair matched the full WAV file and three sampled PNGs byte for byte.
  Other routes and unsampled frames remain unverified.
- Separate instrumented runs reached 8,238 PAL and 8,939 Retro Rewind entry
  points. These included 124 and 158 handwritten functions respectively.
  The compiler save and restore routines made 34.6 million calls on PAL and
  29.5 million on Retro Rewind after combining adjacent register transfers.
  The same routes previously made 151.5 million and 120.4 million calls
  through those routines.

### Analysis coverage

The [local export tools](tools/DECOMPILATION.md)
produce linked PowerPC ELFs and inferred C listings for inspection. A second
run reproduced both indexes and listings byte for byte. Each entry links to
its generated C++ location. The builds share much of the base game.

| Build | Main | StaticR | Kamek | Indexed entries | REA spot checks | Indirect jump diagnostics |
|---|---:|---:|---:|---:|---:|---:|
| PAL | 9,593 | 17,303 | 0 | 26,896 | 8 | 519 in 482 bodies |
| Retro Rewind | 9,607 | 17,426 | 2,806 | 29,839 | 11 | 731 in 693 bodies |

The mod index includes 617 entries overlapping patches and 576 inferred hook
labels. Signatures, indirect branches and register side effects still need
review. Some diagnostics cover virtual calls or indirect tail calls.

## Milestones

| Stage | Delivered |
|---|---|
| 1. Lifter | Disc decryption and wrong-key detection, FST and Yaz0 extraction, DOL loading, REL relocation, Broadway decoding including paired singles and quantized loads/stores. Function and switch discovery, symbol mapping and one C++20 function per guest function with guaranteed tail calls across boundaries. |
| 2. Headless boot | PAL boots from `__start` to the scene loop with MEM1/MEM2, dispatch, HLE trampolines that retain the lifted originals, [cooperative fibers and virtual time](runtime/tests/test_hle_kernel.cpp), DVD, sandboxed NAND saves, IOS, VI, AX and hang/deadlock detection. |
| 3. Graphics and input | Vulkan handles GX packets, vertex transforms, lighting, texture coordinates, TEV, texture palettes and EFB copies. SDL3 and scripts drive [GameCube and Wii Remote input](runtime/tests/test_input.cpp). |
| 4. Audio and movies | [AX mixing](runtime/tests/test_audio.cpp) covers ADPCM, PCM16/8, resampling, envelopes, biquads, effects, master gain and one-shot stops for final-lap music. THP uses locked cache and AI DMA. SDL3 and WAV output run at 32 kHz. |
| 5. Rendering and interpolation | 1×–4× scaling from 640×528, PAL60, widescreen, 1×/2×/4× MSAA, up to 16× AF, sharp display copies, depth of field, bloom and fog. Fixed or uncapped interpolation [pairs item boxes and wheels](runtime/tests/test_gx_interpolator.cpp) and replays copies and clears. |
| 6. Mods and networking | Kamek v2, LR/CTR hooks, Riivolution memory patches and file overlays, WWFC payload size and SHA-256 checks, per-NAND identity, console signing and asynchronous IOS sockets with 60 Hz pacing. |
| 7. Multiplayer, accuracy and portability (in progress) | Split-screen preserves EFB color and depth outside the clear. [Broadway tests](runtime/tests/test_fpu.cpp) check exact `fres` and `frsqrte` estimate bits and single-store truncation. Public races, retail regions and native ports remain open. |

### Accuracy limits

- GPU draw-done and sync interrupts fire immediately. CPU reads of EFB texture
  copies require `--efb-readback`, which waits for the GPU on each copy.
- The first frame needing preserved EFB contents can appear at game rate.
  HUD, lighting and texture matrices stay at game rate. Draws with more than
  ten position matrices skip interpolation.
- Surround and up to four remote speakers share an approximate stereo mix.
  Loud scenes can clip.
- Floating-point exception flags and direct console comparisons remain incomplete.

### Recorded checks

- **Retro Rewind offline** ran for 4,730 retraces with 90.47 seconds of stereo WAV
  audio. All five sampled frames showed motion. At 3× with 2× MSAA, 16× AF and
  60 Hz widescreen, all four additional samples interpolated.
- **EFB readback** wrote 21 of 21 texture copies to guest RAM at 2× with 2× MSAA.
  [Renderer tests](runtime/tests/test_gx_render.cpp) check that interpolated
  frames leave guest memory untouched.
- **Linux** passed 31 Python tests, 98 Rust tests and Clippy. All 302 [runtime tests](runtime/tests)
  passed with Vulkan validation in each of the base, Retro Rewind and WFC builds.
- **Windows x64 under Wine** passed 297 tests. Three symlink tests and the
  Windows Vulkan validation test were skipped.
