# Native player source

This folder holds the `startup` player, a C++20 program that reads the PAL
game files, plus the Retro Rewind folder for that edition, and runs the
opening, menus, Grand Prix, VS races, Battle and Time Trials offline. It does
not execute the original Wii binaries and loads no executable sections,
console keys or saves.

Build it from the repository root with `tools/play-standalone build`, or with
CMake as described in the [guide](../docs/guide.md#building-and-testing-by-hand).
The [guide](../docs/guide.md) also covers options and controls, and
[PROGRESS.md](../PROGRESS.md) lists what is covered and tested.

Comments that cite hexadecimal addresses or original class names point to
the routine whose behavior a function follows, so the two can be compared.
