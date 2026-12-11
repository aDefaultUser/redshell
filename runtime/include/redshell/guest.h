#pragma once

// Metadata `redshell lift` emits next to the lifted code (guest_layout.cpp): where
// the DOL, REL and Kamek images go in guest memory, binary patches, the functions that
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

// Writes the low `size` (1 to 4) bytes of `value`, big-endian, at `address` (any alignment).
struct GuestPatch {
    uint32_t address;
    uint32_t value;
    uint32_t size;
};

// A Kamek module (Pulsar's Code.pul) linked offline at `base`. `image_file` holds its
// relocated code and data (`code_size` bytes); its BSS follows. The runtime places it
// when the guest reaches `ctor_hook` (a `blr` replaced by `__RedShellKamekInit`), then
// runs the constructors in [ctor_start, ctor_end) like Kamek's loader does. With a
// `heap` (the address of an EGG::Heap*), the memory is allocated from that heap there,
// as Pulsar's loader does; otherwise it is reserved above the MEM1 arena at boot.
struct GuestKamek {
    const char* image_file;
    uint32_t base;
    uint32_t code_size;
    uint32_t bss_size;
    uint32_t ctor_start;  // absolute
    uint32_t ctor_end;
    uint32_t ctor_hook;
    uint32_t heap;
    uint32_t sha1_address;  // where the loader records the SHA-1 of the unrelocated code
    uint8_t sha1[20];
};

// A WiiLink WFC payload (Retro WFC's rwfc-payload) relocated offline at `base`, its game
// patches already part of the lifted image. `image_file` holds the relocated payload
// (`size` bytes, placed at boot). When the guest hands the payload it downloaded to its
// entry point (buffer + `entry_offset`), the runtime checks the download against
// `body_sha256` (SHA-256 of everything after the header and salt, from offset 0x130) and
// runs StaticEntry (`base + static_entry_offset`), which skips relocation and patching.
// `image_sha256` is the SHA-256 of `image_file` as the lift wrote it, so the loader places
// only the image the code was lifted from.
struct GuestWwfc {
    const char* image_file;
    uint32_t base;
    uint32_t size;
    uint32_t entry_offset;
    uint32_t static_entry_offset;
    uint32_t version;  // major << 24 | minor << 12 | beta
    uint8_t body_sha256[32];
    uint8_t image_sha256[32];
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
    std::span<const GuestPatch> patches;     // DOL/REL/Kamek patches, in order
    std::span<const HleImport> hle_imports;  // index = HLE slot
    std::span<const GuestSymbol> symbols;    // sorted by address
    std::span<const GuestPatch> boot_patches = {};  // low memory, written once the OS globals are set
    const GuestKamek* kamek = nullptr;
    const GuestWwfc* wwfc = nullptr;
};

// Called by HLE trampolines (`fn_X` of an overridden function): runs the handler bound to `slot`.
void hle_call(uint32_t slot, PpcContext& ctx, Memory& mem);

}  // namespace redshell
