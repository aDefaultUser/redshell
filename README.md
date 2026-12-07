# RedShell

RedShell is a clean-room static recompilation project for Mario Kart Wii (PAL
`RMCP01`). It decrypts the disc, extracts `main.dol` and `StaticR.rel`, links the
REL at its real load address, lifts every PowerPC 750CL (Broadway) instruction
to readable C++20, and builds the result against a small native runtime with a
Vulkan + SDL3 host scaffold.

The repository contains no game data, no console keys and no generated game code.
Everything derived from your disc is written under `build/`, which is gitignored.

## Layout

```
crates/
  redshell-disc/   Wii ISO parsing, AES-128-CBC partition decryption, FST, Yaz0
  redshell-ppc/    DOL/REL loading and relocation, dtk symbols, Broadway decoder,
                   disassembler, function/jump-table analysis, C++20 code generator
  redshell-cli/    the `redshell` binary: inspect, extract, lift
runtime/
  include/redshell/ PpcContext, Memory, ALU/FPU/paired-single helpers, dispatch,
                   hooks, layered VFS, Vulkan host
  src/             runtime implementation (vk_host.cpp is the Vulkan + SDL3 scaffold)
  tests/           GoogleTest suites; fixtures/sample_guest is lifted from a
                   hand-assembled program in crates/redshell-ppc/tests/sample_guest.rs
  tools/           guest_check (links the lifted game), vk_smoke (window demo)
keys/              put your common key here (gitignored)
CMakeLists.txt     redshell_runtime, redshell_host, tests, optional lifted game
```

### How lifting works

* **Loading.** `main.dol` is parsed into sections. `StaticR.rel` is Yaz0-decoded
  if needed and statically linked at a pinned address (`0x805102E0` for PAL, BSS
  at `0x809BD6E0` to match the doldecomp/mkw layout). All `R_PPC_*` relocations
  against the DOL and the module itself are applied; the relocated image is
  written next to the generated code.
* **Manifest.** Modules, load addresses, symbol files and binary patches are
  described by a `Manifest` (`--manifest file.json`, or the MKW default). The
  `patches` list writes words over the loaded image before analysis, which is
  where offline Kamek/Pulsar-style code patches will plug in.
* **Analysis.** Entry points come from the DOL entry, symbols, REL
  prolog/epilog/unresolved, relocated code pointers, and every `bl`/`b` target.
  Weaker evidence (unrelocated data words, `lis`/`addi` constants, code after a
  function's last reachable instruction) is accepted only if everything it
  reaches decodes, which keeps data tables in `.init` out of the lifted code.
  A function is the code reachable from its entry without leaving
  `[entry, next entry)`; leaving the range is a guaranteed tail call
  (`[[clang::musttail]]`), so splitting a function is always correct. CodeWarrior
  switch tables are recovered, including bases hoisted far above the `bctr`, and
  become `switch` statements over local labels.
* **Code generation.** One C++ function per guest function
  (`void fn_80004000(PpcContext&, Memory&)`), one line per instruction with its
  disassembly as a comment, sharded into `shard_NNNN.cpp` files, plus
  `functions.h`, a sorted `dispatch_table.cpp` for indirect calls, a
  `CMakeLists.txt` fragment, `manifest.json` and `lift_report.txt`.
* **Runtime.** Guest memory is a 4 GiB host reservation with MEM1/MEM2 mapped at
  their cached, uncached and physical addresses (shared pages via `memfd`), so a
  guest address is just `base + address`. Unmapped guest accesses fault instead
  of touching host memory. Paired-single loads/stores go through the GQRs.

## Requirements

* Rust (stable, edition 2021) and Cargo
* CMake >= 3.25, Ninja, Clang (C++20; guaranteed tail calls via `[[clang::musttail]]`
  are required for the generated code. GCC builds only where `[[gnu::musttail]]` exists)
* SDL3, Vulkan loader and headers, GoogleTest (system packages)
* Linux (the memory model uses `mmap`/`memfd_create`)
* Your own Mario Kart Wii disc image and the Wii common key

## Build and run

The Wii common key is not included. Provide it as 16 raw bytes (or 32 hex
characters) in `keys/wii-common-key.bin`, via `REDSHELL_COMMON_KEY=<hex>`, or with
`--common-key <file>`. A wrong key is detected from the partition's H0 hashes.

```sh
# Tools and Rust tests
cargo build --release
cargo test

# Disc information, then extract main.dol + StaticR.rel (drop --code-only for the full FST)
./target/release/redshell inspect /path/to/MarioKart.iso
./target/release/redshell extract /path/to/MarioKart.iso --code-only --out build/extracted

# Lift to C++20 (fails and lists addresses if any instruction is unsupported)
./target/release/redshell lift build/extracted --out build/generated
# Optional decomp symbols (CC0, doldecomp/mkw config/RMCP01/{symbols.txt,module/symbols.txt}):
./target/release/redshell lift build/extracted --out build/generated \
    --symbols build/symbols/symbols.txt --rel-symbols build/symbols/rel_symbols.txt

# Runtime, unit tests, and the lifted game library
cmake -S . -B build/cmake -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release \
      -DREDSHELL_GENERATED_DIR=$PWD/build/generated
ninja -C build/cmake
ctest --test-dir build/cmake
./build/cmake/redshell_guest_check     # links every lifted function, checks dispatch
./build/cmake/redshell_vk_smoke 300    # opens a Vulkan window for 300 frames
```

`lift` options: `--rel-base <hex>` and `--rel-bss <hex>` pin the module,
`--shard-size <n>` sets functions per shard (default 300), `--manifest <json>`
replaces the default layout, `--allow-unsupported` emits traps instead of failing.

When the lifter changes, regenerate the C++ fixture used by the runtime tests with
`REDSHELL_BLESS=1 cargo test -p redshell-ppc --test sample_guest`.

## Milestones

1. **Done:** disc decryption and extraction, DOL/REL loading with relocation,
   complete Broadway decoder (0 unsupported instructions across RMCP01
   `main.dol` + `StaticR.rel`), C++20 lifter with dispatch table, runtime core,
   layered VFS, Vulkan + SDL3 scaffold, all of it compiling with Clang.
2. **Next:** boot path. Load DOL/REL data sections into guest memory from the
   manifest, run `__start`, HLE or replace OS services (threads and contexts,
   interrupts, `OSLink` for the pre-linked REL), and stub hardware registers
   (`0xCC00xxxx`/`0xCD00xxxx`).
3. **Later:** GX command processor to Vulkan, audio (DSP/AX), input, DVD through
   the VFS, and Retro Rewind / Pulsar patch layering through manifest overlays.

## Known limitations

* `frsqrte`/`fres` use Broadway's estimate structure (32-segment base/slope table,
  exact special cases) with analytically derived tables accurate to better than
  1/4096. They are deterministic but not yet verified bit-for-bit against hardware.
* Paired-single quantization truncates toward zero after scaling and saturating.
* Single-precision stores (`stfs` and friends) convert with `static_cast<float>`,
  which rounds by the host mode and quiets signaling NaNs. Broadway truncates the
  mantissa bits and preserves sNaN payloads; this is planned for the accuracy pass.
* `blr` returns to the host caller. Code that rewrites LR to jump elsewhere
  (`OSLoadContext`, `longjmp`-style switches) needs runtime support in milestone 2.
* About 460 `bctr` instructions have no recovered jump table; they dispatch at run
  time and fault if the target is not a lifted entry point.
* Cache, TLB and barrier instructions are no-ops on the flat memory model.
