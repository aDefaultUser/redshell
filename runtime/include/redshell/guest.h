#pragma once

// Metadata `redshell lift` emits next to the lifted code (guest_layout.cpp): where
// the DOL and REL images go in guest memory, binary patches, the functions that
// are replaced by runtime handlers (HLE imports) and the names of lifted functions.

#include <cstdint>
#include <span>

#include "redshell/dispatch.h"

namespace redshell {

// A DOL text or data section, copied from `file_offset` in main.dol to `address`.
struct GuestSection {
    uint32_t file_offset;
    uint32_t address;
    uint32_t size;
    bool code;
};

// A REL linked offline at `base`. `image_file` (in the generated directory) holds the
// module file with every relocation applied; entry points are absolute, 0 if absent.
struct GuestModule {
    const char* name;
    const char* image_file;
    uint32_t id;
    uint32_t base;
    uint32_t size;
    uint32_t bss;
    uint32_t bss_size;
    uint32_t prolog;
    uint32_t epilog;
    uint32_t unresolved;
};

struct GuestPatch {
    uint32_t address;
    uint32_t word;
};

// A lifted function whose body is replaced by the runtime handler registered as `name`.
// `original` is the lifted body, for handlers that observe a call and then run it.
struct HleImport {
    uint32_t address;
    const char* name;
    GuestFunction original;
};

struct GuestSymbol {
    uint32_t address;
    const char* name;
};

struct GuestLayout {
    uint32_t entry;
    std::span<const GuestSection> dol_sections;
    uint32_t bss_address;
    uint32_t bss_size;
    std::span<const GuestModule> modules;
    std::span<const GuestPatch> patches;
    std::span<const HleImport> hle_imports;  // index = HLE slot
    std::span<const GuestSymbol> symbols;    // sorted by address
};

// Called by HLE trampolines (`fn_X` of an overridden function): runs the handler bound to `slot`.
void hle_call(uint32_t slot, PpcContext& ctx, Memory& mem);

}  // namespace redshell
