# Recovering and running local C++

Run `redshell lift` as described in the [build guide](../README.md#quick-start)
for the base game or [Retro Rewind](../README.md#retro-rewind-and-other-pulsar-mods).
Use the same extracted files, symbol files and mod version throughout. Generated
ELFs, source trees and evidence contain game data. Keep them under `build/` and
out of Git.

## Build and play recovered C++

After lifting the game, use Python 3.10+ and the standard Linux build tools.
The automatic passes run directly on the generated C++ without Ghidra. Use
the pair of commands for the version you lifted.

```sh
./tools/build-recovered pal
./tools/play-native pal --recovered

./tools/build-recovered retro
./tools/play-native retro --recovered
```

The [build script](build-recovered) reads `build/generated` or
`build/generated-rr`, builds a separate player under
`build/native/<version>/cmake` and checks every dispatch entry. It uses six
build jobs by default. Set `CMAKE_BUILD_PARALLEL_LEVEL` to change that.
Omit `--recovered` at launch to select the original player. Both players
share the save directory for that version unless you supply `--nand-dir`.

Open `build/native/<version>/src/index.tsv`. The `source` and `line` columns
locate each dispatch entry in C++. The `helper_line` column points to a
standalone calculation where available. The `kind` column describes the
code that runs.

| Kind | Implementation |
|---|---|
| `manual` | A trusted local C++ replacement checked against the original body hash. |
| `helper` | A function with ordinary integer parameters and a memory argument if needed. A wrapper passes inputs and restores results and scratch registers. |
| `expression` | Integer expressions that still access CPU flags through the register context. |
| `tail` | Recovered argument calculations followed by the original tail call. |
| `registers` | A complete compiler save or restore sequence reduced to a register transfer or loop. |
| `structured` | Conditionals and loops recovered from local jumps. Statements still reference guest state. |
| `lifted` | The original generated C++ body. |
| `host` | A runtime handler. The original function remains available under its `orig_` symbol. |

The index retains the original symbol alongside its readable name. To include
the inferred mod hook names, pass `--symbols build/rea/retro/functions.tsv`
after [exporting the matching image](#inspect-specific-functions-in-rea).
The build checks that the symbol addresses match the dispatch table.

### Check a local replacement

Keep hand-written bodies outside `src/`. Regeneration replaces files in that
directory. For each replacement, create a file named with the eight uppercase
hex digits from the index followed by `.inc`. Begin it with two lines like
these, replacing the placeholder with the row's `original_sha256`.

```cpp
// original-sha256: <64 lowercase hex digits>
// DescriptiveFunctionName
```

Follow those lines with the statements inside the function. The available
parameters are `PpcContext& ctx` and `Memory& mem`. Check memory access order,
condition flags, scratch registers and tail calls against the original lift.
The hash binds the replacement to the original body. It cannot verify the
replacement's behavior. Only compile trusted files.

```sh
./tools/build-recovered pal --overrides build/native/overrides/pal
./tools/build-recovered retro --overrides build/native/overrides/retro
```

Pass `--overrides` on each rebuild that should include those replacements.
Omitting it restores automatic recovery. The generator rejects missing entry
points, stale hashes, unknown replacements and attempts to replace host
handlers. The public repository contains only the recovery tools and
synthetic tests. See the [local test results](../PROGRESS.md#code-recovery).

For an offline comparison use each build's `redshell_boot` with the matching
`--generated` directory. Run from separate empty working directories with
absolute paths, copies of the same test save and identical scripted inputs.
Unset `REDSHELL_KEYS_BIN` and `REDSHELL_NET_TRACE`. Pass the same
`--wii-seconds 850000000` to both runs so the game starts at the same time.
Capture each retrace with `--render --frame-hashes video.tsv` and each mix
with `--dump-wav test.wav`. Follow the [comparison example](../docs/guide.md#comparing-two-recordings)
to test both files together. A matching run establishes agreement with the
reference for that route and configuration. Keep the source of each
recording and the exact inputs with the results.

## Standalone gameplay modules

This workflow is for developers maintaining local gameplay source. The
repository ships the build tools and synthetic tests. The game-specific
headers, adapters and recordings stay on the machine where they were
recovered. Back up your private source before cleaning `build/`.

Create one directory per module under `build/port/modules/`. For example,
a module named `timing` has these files.

| Path under `timing/` | Purpose |
|---|---|
| `timing.hpp` | Self-contained C++20 types and inline functions that operate on ordinary values. |
| `test.cpp` | A standalone test program with `main()`. Use checks that run in Release builds. |
| `shared/ADDRESS.inc` | Optional adapter for an identical original function in both builds. |
| `pal/ADDRESS.inc`, `retro/ADDRESS.inc` | Adapters specific to the selected version. |

Build and run the tests without configuring the Wii runtime or generating
game code. Use `-DREDSHELL_MODULES_DIR=/absolute/path/to/modules` to test a
separate copy with only the headers and tests. To build your own standalone
executable, also pass `-DREDSHELL_PORT_MAIN=/absolute/path/to/main.cpp`.
That program can include headers such as `"timing/timing.hpp"`.

```sh
cmake -S port -B build/port/standalone -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/port/standalone
ctest --test-dir build/port/standalone --output-on-failure
```

### Use modules in a playable build

Each adapter follows the [checked replacement format](#check-a-local-replacement).
Pick an eight-digit uppercase address from the matching lift's index. Read
the inputs, call the portable function and restore the observable register,
flag and memory effects. The generator includes the module header before the
affected functions. It rejects duplicate adapters, stale hashes, unknown
addresses and replacements of host handlers. It checks hashes separately
for each version you build. Compare shared adapters against both originals.

```sh
./tools/build-recovered pal --port
./tools/play-native pal --port
./tools/build-recovered retro --port
./tools/play-native retro --port
```

Keep `--port` immediately after the version. Add `--overrides DIR` and
`--symbols FILE` to the build command if you use those inputs. Module
adapters take priority over earlier inline replacements at the same address.
Each player has its own `build/port/<version>/src/index.tsv`. Rows with
`kind=module` name the module in the final column. Rebuild after changing
an adapter. CMake tracks included headers directly.

For a profiled build, run `./tools/build-optimized pal --port` after
building the module player and launch with
`./tools/play-native pal --port --optimized`. Substitute `retro` for the mod.
The [training options](../docs/guide.md#profile-guided-optimization) also apply.
The player still uses guest dispatch for its other systems. See the
[standalone and integrated checks](../PROGRESS.md#native-gameplay-modules).

## Inspect specific functions in REA

From the repository root, export a big-endian PowerPC ELF32 image of the game
after relocation and patching. The ELF contains the original bodies of functions
that the host runtime replaces. It is an analysis image. Use `redshell_play` to play.

```sh
cargo build --release
target/release/redshell export-elf build/generated/manifest.json --out build/rea/pal
target/release/redshell export-elf build/generated-rr/manifest.json --out build/rea/retro
```

Open the desired `program.elf` with REA's Ghidra provider. Search `functions.tsv`
for a name or address and use the address in `batch_decompile`. Compare both
images at the same game address to see what the mod changed. Save the evidence
bundle locally and close the target before opening the other image. Check the
bundle's artifact SHA-256 against the exact ELF you analyzed.

## Decompile all discovered entries

The bulk exporter uses Ghidra's headless decompiler with the Broadway language.
It reads the lifter's entry points, tail calls, switch targets and globals. The
PAL small-data bases are set only when the corresponding startup instructions
match. A switch override is applied only when every target belongs to its owner.

The following setup was tested with Python 3, Ghidra 12.2 and a compatible JDK on
Linux x86-64. If your Ghidra installation already supports
`PowerPC:BE:32:Gekko_Broadway`, pass its installation root with `--ghidra` and
skip the setup. Otherwise use a private copy of Ghidra. These commands use only
the language definitions and license from the public
[GameCube Loader release](https://github.com/Cuyler36/Ghidra-GameCube-Loader/releases/tag/1.3.1).

```sh
set -e
dest="$PWD/build/decomp/tools"
mkdir -p "$dest"
test ! -e "$dest/ghidra"
cp -a /opt/ghidra "$dest/ghidra"
(
    cd "$dest"
    curl -fL -o gekko.zip https://github.com/Cuyler36/Ghidra-GameCube-Loader/releases/download/1.3.1/GameCubeLoader-1.3.0-921504c-Ghidra_12.1.zip
    echo "9892f28fc1e7f19bb3fcec7cfb4ad2ab7504503b571d93de8b142a6f7bec8ed0  gekko.zip" | sha256sum -c -
    unzip gekko.zip 'GameCubeLoader/data/languages/*' GameCubeLoader/LICENSE
    lang="$dest/ghidra/Ghidra/Processors/PowerPC/data/languages"
    cp GameCubeLoader/data/languages/* "$lang/"
    cd "$lang"
    "$dest/ghidra/Ghidra/Features/Decompiler/os/linux_x86_64/sleigh" ppc_gekko_broadway.slaspec
)
```

Run either command for the build you lifted. Each run exports its own ELF and
validates the number of recovered bodies and native addresses. The wrapper
requires a new output directory to protect existing work. For another pass use
`--out build/decomp/another-run`. Lower `--jobs` on smaller machines.

```sh
GHIDRA_HEADLESS_MAXMEM=5G tools/decompile.py pal --jobs 10
GHIDRA_HEADLESS_MAXMEM=5G tools/decompile.py retro --jobs 10
```

Open `build/decomp/pal/index.tsv` or `build/decomp/retro/index.tsv`.
Each row locates the decompiled C in `src/` and the native C++ shard and line.
Paths are relative to the index. An `orig_` symbol identifies the lifted body
behind a host replacement. The `patched` column records overlap with a code
patch. New mod functions are in `Kamek`. The mod's `hooks.md` links branch
targets to both representations. A hook name is inferred from a patch site
and can represent several callers.

## Interpretation

The C files are decompiler output with inferred types. They are useful for
reading loops, conditions and calls. The native build compiles the C++ shards.
The decompiler can miss side effects in registers, especially condition flags
used by the caller after a hand-written hook. Check the corresponding PowerPC
comments in the shard when interpreting these cases. Indirect jump warnings
can include virtual calls and unresolved switches. A successful export means
each discovered entry produced a body. It does not establish correct types,
complete code discovery or equivalence to the original source.
