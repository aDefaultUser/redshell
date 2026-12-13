# RedShell progress

**The native player runs PAL Mario Kart Wii (`RMCP01`) and Retro Rewind 6.13.5
offline on Linux, from the opening through Grand Prix races and Time Trials.**
It is a partial implementation. See the [README](README.md) for setup.

## Coverage

| Area | State |
|---|---|
| Opening and title | English widescreen opening, title screen and idle timeout in both editions |
| Licenses | License creation and selection screens. Nothing is read from or written to a save, and `--saved` picks a built-in existing license |
| Menus | Main and single player menus, driver, vehicle, cup and course selection, options and Retro Rewind settings pages |
| Grand Prix | Offline cups with eleven CPU racers that drive, course flyover, countdown, laps, race HUD and results |
| Time Trials | Trial races, results, retry and ghost replay |
| Racing | Kart physics and handling, drifting, tricks, kart contacts, course objects, item boxes and mushrooms, pause menu |
| Timing | Game logic on a fixed 59.94 Hz clock. Presentation interpolates toward a default target of 165 FPS, which is not guaranteed |
| Input | Keyboard and SDL3 gamepads. Tested with virtual SDL gamepads. The PS5 controls are a button mapping and were not tested on a physical controller |
| Not yet included | VS races, Battle, most items, much of the audio, other languages, 4:3, online play and saving |

## Verification

These checks ran on Linux and compare builds of this source with each other.
None of them compares against physical Wii hardware, and they do not show
exact parity with the original game. The scripted routes and displays, which
render frames, ran offscreen with Mesa Zink on RADV and a Radeon RX 9070 XT
and with SDL's dummy audio device.

### Earlier field and comparison results

These results come from development runs before the release checks below.

- **Courses and CPU racers.** 348 waypoint field tests loaded. The test
  driver finished 312 of them and 297 fields finished completely. CPU racers
  finished 3,627 of 3,828 races. They were returned to the track 10,905 times
  in total, and each such return is counted as a relocation.
- **Build comparison.** Ten scripted PAL and Retro Rewind Grand Prix and Time
  Trial routes, 50,000 frames in total, gave identical display hashes and
  identical WAV output in Clang Release, GCC Release, and Clang with
  AddressSanitizer and UndefinedBehaviorSanitizer.

### Release checks

- **Scripted displays.** The PAL and Retro Rewind editions each played 4,250
  scripted displays. The display hashes and WAV of each edition matched that
  edition's last playable standalone build before this migration, byte for
  byte.
- **Tests.** CTest passed 21 of 21 tests with GCC Release, Clang Release, and
  Clang with AddressSanitizer and UndefinedBehaviorSanitizer.

## Known gaps

- Only English, widescreen and the default unlock state are covered.
- Some menu pages and race effects still draw differently from the original,
  and several race sounds are missing.
- Live audio is not guaranteed to match sample for sample. The `--hash`
  WAV mix is the one used for comparisons.
- Course objects whose model data is not supported yet are skipped.
- Other GPU drivers may round filtered textures differently from Zink.
