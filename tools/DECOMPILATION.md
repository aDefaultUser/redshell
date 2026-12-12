# Reading a local PAL build

Run `redshell lift` as described in the [build guide](../README.md#quick-start)
for the base game or [Retro Rewind](../README.md#retro-rewind-and-other-pulsar-mods).
Use the same extracted files, symbol files and mod version throughout. Generated
ELFs, source trees and evidence contain game data. Keep them under `build/` and
out of Git.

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
