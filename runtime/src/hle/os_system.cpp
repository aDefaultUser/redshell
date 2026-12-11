// OS services outside threading: debug output, fatal errors, module linking, power
// and reset requests, and the hardware leaves OSInit reaches (SRAM, memory protection,
// audio system reset), which have nothing to do without the hardware.

#include <openssl/evp.h>

#include <cstring>
#include <string>

#include "hle/abi.h"
#include "hle/format.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"
#include "redshell/loader.h"

namespace redshell::hle {
namespace {

std::string format_call(PpcContext& ctx, Memory& mem, uint32_t format_reg) {
    GuestArgs args = GuestArgs::from_call(ctx, mem, format_reg + 1);
    return format_guest(mem, read_string(mem, ctx.r[format_reg]), args);
}

void os_report(PpcContext& ctx, Memory& mem) { System::get().report(format_call(ctx, mem, 3)); }

void os_vreport(PpcContext& ctx, Memory& mem) {
    GuestArgs args = GuestArgs::from_va_list(mem, ctx.r[4]);
    System::get().report(format_guest(mem, read_string(mem, ctx.r[3]), args));
}

// From a guest thread or an interrupt handler this throws KernelStop, so guest code
// after a noreturn call never runs.
void stop(const std::string& reason, bool failure) { Kernel::get().stop(reason, failure); }

// OSPanic(file, line, format, ...)
void os_panic(PpcContext& ctx, Memory& mem) {
    const std::string message = format_call(ctx, mem, 5);
    if (System::active()) System::get().report(message + "\n");
    stop("OSPanic in " + read_string(mem, ctx.r[3]) + ":" + std::to_string(ctx.r[4]) + ": " + message, true);
}

// OSFatal(GXColor fg, GXColor bg, const char* message)
void os_fatal(PpcContext& ctx, Memory& mem) { stop("OSFatal: " + read_string(mem, ctx.r[5]), true); }

void guest_exit(PpcContext& ctx, Memory&) { stop("the game called exit(" + std::to_string(ctx.r[3]) + ")", false); }

void ppc_halt(PpcContext&, Memory&) { stop("the game halted the CPU (PPCHalt)", false); }

void power_request(PpcContext&, Memory&) { stop("the game requested a reset, shutdown or return to the menu", false); }

void unhandled_exception(PpcContext& ctx, Memory&) {
    stop("unhandled guest exception " + std::to_string(ctx.r[3] & 0xFF), true);
}

// Functions that switch contexts by rewriting the saved PC have no meaning with host fibers.
void unexpected(PpcContext& ctx, Memory&) {
    char message[96];
    std::snprintf(message, sizeof(message), "native scheduler internals were called (LR=%08X)", ctx.lr);
    report_fault(message, ctx.lr);
    throw GuestFault(message, ctx.lr);
}

void return_zero(PpcContext& ctx, Memory&) { return_u32(ctx, 0); }
void return_true(PpcContext& ctx, Memory&) { return_bool(ctx, true); }
void nothing(PpcContext&, Memory&) {}

// ---------------------------------------------------------------- modules

// OSModuleHeader fields.
namespace rel {
constexpr uint32_t kNext = 0x04;
constexpr uint32_t kPrev = 0x08;
constexpr uint32_t kSectionCount = 0x0C;
constexpr uint32_t kSectionInfo = 0x10;
constexpr uint32_t kNameOffset = 0x14;
constexpr uint32_t kVersion = 0x1C;
constexpr uint32_t kRelOffset = 0x24;
constexpr uint32_t kImpOffset = 0x28;
constexpr uint32_t kImpSize = 0x2C;
constexpr uint32_t kBssSection = 0x33;
constexpr uint32_t kProlog = 0x34;
constexpr uint32_t kEpilog = 0x38;
constexpr uint32_t kUnresolved = 0x3C;
}  // namespace rel
constexpr uint32_t kModuleListHead = 0x800030C8;
constexpr uint32_t kModuleListTail = 0x800030CC;

// OSLink(OSModuleHeader* module, void* bss). The REL was linked offline at a pinned
// address, so the code lifted from it only runs there: the module must have been read
// to that address. Its relocated image replaces the file contents, the header is
// rewritten the way OSLink leaves it, and the BSS is cleared.
[[noreturn]] void link_fault(const char* name, const char* what, uint32_t address) {
    char message[160];
    std::snprintf(message, sizeof(message), "OSLink: %s: %s (%08X)", name, what, address);
    report_fault(message, address);
    throw GuestFault(message, address);
}

void os_link(PpcContext& ctx, Memory& mem) {
    System& system = System::get();
    const uint32_t module = ctx.r[3], bss = ctx.r[4];
    if (!valid_guest_ptr(module, rel::kUnresolved + 4)) return return_bool(ctx, false);
    const uint32_t id = mem.read32(module);
    const auto& modules = system.layout().modules;
    for (size_t i = 0; i < modules.size(); ++i) {
        const GuestModule& lifted = modules[i];
        if (lifted.id != id) continue;
        if (module != lifted.base || bss != lifted.bss) {
            char message[256];
            std::snprintf(message, sizeof(message),
                          "OSLink: %s was loaded at %08X (BSS %08X) but lifted for %08X (BSS %08X); re-lift with "
                          "--rel-base/--rel-bss to match",
                          lifted.name, module, bss, lifted.base, lifted.bss);
            report_fault(message, module);
            throw GuestFault(message, module);
        }
        const std::vector<uint8_t>& image = system.image().module_images[i];
        if (!mem.copy_in(module, image)) link_fault(lifted.name, "the module image does not fit in RAM", module);
        if (lifted.bss_size != 0 && !valid_guest_ptr(bss, lifted.bss_size)) link_fault(lifted.name, "the BSS is not in RAM", bss);
        const uint32_t sections = mem.read32(module + rel::kSectionCount);
        const uint32_t table = mem.read32(module + rel::kSectionInfo) + module;
        if (sections > 0xFFFF || !valid_guest_ptr(table, 8 * sections)) {
            link_fault(lifted.name, "the section table is outside the module", table);
        }
        mem.write32(module + rel::kSectionInfo, table);
        if (mem.read32(module + rel::kNameOffset) != 0) {
            mem.write32(module + rel::kNameOffset, mem.read32(module + rel::kNameOffset) + module);
        }
        if (mem.read32(module + rel::kVersion) >= 1) {
            mem.write32(module + rel::kRelOffset, mem.read32(module + rel::kRelOffset) + module);
            const uint32_t imports = mem.read32(module + rel::kImpOffset) + module;
            const uint32_t imports_size = mem.read32(module + rel::kImpSize) & ~7u;
            if (!valid_guest_ptr(imports, imports_size)) link_fault(lifted.name, "the import table is outside RAM", imports);
            mem.write32(module + rel::kImpOffset, imports);
            for (uint32_t at = imports; at < imports + imports_size; at += 8) {
                mem.write32(at + 4, mem.read32(at + 4) + module);
            }
        }
        for (uint32_t s = 0; s < sections; ++s) {
            const uint32_t entry = table + 8 * s;
            const uint32_t offset = mem.read32(entry);
            if (offset != 0) {
                mem.write32(entry, offset + module);
            } else if (mem.read32(entry + 4) != 0) {
                mem.write32(entry, bss);
                mem.write8(module + rel::kBssSection, s);
            }
        }
        mem.write32(module + rel::kProlog, lifted.prolog);
        mem.write32(module + rel::kEpilog, lifted.epilog);
        mem.write32(module + rel::kUnresolved, lifted.unresolved);
        fill(mem, bss, lifted.bss_size, 0);
        // Append to the OS module list.
        const uint32_t tail = mem.read32(kModuleListTail);
        mem.write32(module + rel::kNext, 0);
        mem.write32(module + rel::kPrev, tail);
        mem.write32(tail != 0 ? tail + rel::kNext : kModuleListHead, module);
        mem.write32(kModuleListTail, module);
        system.milestone(std::string(lifted.name) + " linked (OSLink)");
        return return_bool(ctx, true);
    }
    system.log("OSLink: module id %u was not lifted", id);
    return_bool(ctx, false);
}

void os_unlink(PpcContext& ctx, Memory& mem) {
    const uint32_t module = ctx.r[3];
    if (!valid_guest_ptr(module, rel::kPrev + 4)) return return_bool(ctx, false);
    const uint32_t next = mem.read32(module + rel::kNext), prev = mem.read32(module + rel::kPrev);
    if ((next != 0 && !valid_guest_ptr(next, rel::kPrev + 4)) || (prev != 0 && !valid_guest_ptr(prev, rel::kNext + 4))) {
        return return_bool(ctx, false);
    }
    mem.write32(next != 0 ? next + rel::kPrev : kModuleListTail, prev);
    mem.write32(prev != 0 ? prev + rel::kNext : kModuleListHead, next);
    mem.write32(module + rel::kNext, 0);
    mem.write32(module + rel::kPrev, 0);
    return_bool(ctx, true);
}

// ---------------------------------------------------------------- Kamek

// Replaces the `blr` at the end of EGG::BaseSystem::initMemory, where Pulsar's loader
// takes over on a console: allocates the module's memory from the game heap like the
// loader does (`heap->alloc(size, 32)`, which must return the address it was linked
// for), places the Kamek module linked offline (its game patches are already part of
// the lifted image), writes the low-memory patches, records the SHA-1 Pulsar checks and
// runs the module's constructors. Returning acts as the `blr`.
void kamek_init(PpcContext& ctx, Memory& mem) {
    System& system = System::get();
    const GuestKamek* kamek = system.layout().kamek;
    if (kamek == nullptr || system.kamek_loaded()) return;
    system.kamek_loaded() = true;
    if (!valid_guest_ptr(kamek->sha1_address, sizeof(kamek->sha1)))
        link_fault("Kamek", "the SHA-1 record is outside RAM", kamek->sha1_address);
    if (kamek->ctor_end < kamek->ctor_start || (kamek->ctor_end != kamek->ctor_start &&
                                                 !valid_guest_ptr(kamek->ctor_start, kamek->ctor_end - kamek->ctor_start)))
        link_fault("Kamek", "the constructor table is outside RAM", kamek->ctor_start);
    const uint32_t r3 = ctx.r[3], r4 = ctx.r[4], r5 = ctx.r[5], lr = ctx.lr;
    if (kamek->heap != 0) {
        constexpr uint32_t kHeapAlloc = 0x14;  // EGG::Heap::alloc(size, align) in the vtable
        if (!valid_guest_ptr(kamek->heap, 4)) link_fault("Kamek", "the heap pointer is outside RAM", kamek->heap);
        const uint32_t heap = mem.read32(kamek->heap);
        const uint32_t vtable = valid_guest_ptr(heap, 4) ? mem.read32(heap) : 0;
        if (!valid_guest_ptr(vtable, kHeapAlloc + 4))
            link_fault("Kamek", "no heap to allocate the module from", kamek->heap);
        const uint32_t block =
            call_guest(ctx, mem, mem.read32(vtable + kHeapAlloc), {heap, kamek->code_size + kamek->bss_size, 32});
        if (block != kamek->base) {
            char message[192];
            std::snprintf(message, sizeof(message),
                          "Kamek: the heap allocated the module at %08X but it was lifted for %08X; re-lift with "
                          "--kamek-base 0x%08X",
                          block, kamek->base, block);
            report_fault(message, block);
            throw GuestFault(message, block);
        }
    }
    const std::vector<uint8_t>& image = system.image().kamek_image;
    if (!mem.copy_in(kamek->base, image) || !fill(mem, kamek->base + kamek->code_size, kamek->bss_size, 0)) {
        link_fault("Kamek", "the module does not fit in RAM", kamek->base);
    }
    apply_boot_patches(mem, system.layout());
    for (uint32_t i = 0; i < sizeof(kamek->sha1); ++i) mem.write8(kamek->sha1_address + i, kamek->sha1[i]);

    uint32_t constructors = 0;
    for (uint32_t at = kamek->ctor_start; at < kamek->ctor_end; at += 4) {
        if (const uint32_t ctor = mem.read32(at)) {
            call_guest(ctx, mem, ctor, {});
            ++constructors;
        }
    }
    // The caller of initMemory sees the registers a `blr` would leave.
    ctx.r[3] = r3;
    ctx.r[4] = r4;
    ctx.r[5] = r5;
    ctx.lr = lr;
    char where[24];
    std::snprintf(where, sizeof(where), " at %08X", kamek->base);
    system.milestone("Kamek initialized (" + std::to_string(constructors) + " constructors" + where + ")");
}

// ---------------------------------------------------------------- WiiLink WFC

namespace wwfc {
constexpr char kMagic[] = "WWFC/Payload";
constexpr uint32_t kTotalSize = 0x0C;
constexpr uint32_t kSignature = 0x10;
constexpr uint32_t kBody = 0x130;  // after the header (magic, size, signature) and the salt
constexpr uint32_t kVersion = 0x144;
constexpr uint32_t kInfoEnd = 0x1A4;

std::string version(uint32_t v) {
    return std::to_string(v >> 24) + "." + std::to_string((v >> 12) & 0xFFF) + "." + std::to_string(v & 0xFFF);
}
}  // namespace wwfc

}  // namespace

// Code.pul's HandleResponse checks the payload it downloaded (magic, size, salt and its
// RSA-2048 signature) and calls buffer + entry_point with r3 = buffer, which relocates the
// payload there and patches the game. The lifted payload only runs at the base it was
// relocated for, with its patches already in the image, so this checks that the server
// sent exactly the lifted payload and then enters it through StaticEntry at that base.
bool wwfc_handoff(PpcContext& ctx, Memory& mem, uint32_t target) {
    if (!System::active() || System::get().layout().wwfc == nullptr) return false;
    System& system = System::get();
    const GuestWwfc& lifted = *system.layout().wwfc;
    const uint32_t buffer = ctx.r[3];
    if (target != buffer + lifted.entry_offset || !Memory::is_mapped(buffer, wwfc::kInfoEnd)) return false;
    for (uint32_t i = 0; i < sizeof(wwfc::kMagic) - 1; ++i) {
        if (mem.read8(buffer + i) != static_cast<uint8_t>(wwfc::kMagic[i])) return false;
    }
    const uint32_t size = mem.read32(buffer + wwfc::kTotalSize);
    const uint32_t version = mem.read32(buffer + wwfc::kVersion);
    bool same = size == lifted.size && Memory::is_mapped(buffer, size);
    if (same) {
        uint8_t digest[EVP_MAX_MD_SIZE];
        unsigned int length = 0;
        same = EVP_Digest(mem.host(buffer + wwfc::kBody), size - wwfc::kBody, digest, &length, EVP_sha256(),
                          nullptr) == 1 &&
               length == sizeof(lifted.body_sha256) && std::memcmp(digest, lifted.body_sha256, length) == 0;
    }
    if (!same) {
        system.log("Retro WFC: the server sent payload v%s (%u bytes) but v%s (%u bytes) was lifted; they differ",
                   wwfc::version(version).c_str(), size, wwfc::version(lifted.version).c_str(), lifted.size);
        constexpr char kMessage[] =
            "Retro WFC payload from server does not match the lifted payload; re-download rwfc-payload and re-lift";
        report_fault(kMessage, target);
        throw GuestFault(kMessage, target);
    }
    // Readers of the header see the server's signature and this request's salt. The magic
    // is the same, and the size word stays the relocated end pointer the payload expects.
    for (uint32_t at = wwfc::kSignature; at < wwfc::kBody; at += 4) {
        mem.write32(lifted.base + at, mem.read32(buffer + at));
    }
    system.milestone("Retro WFC payload verified and activated (v" + wwfc::version(version) + ")");
    ctx.r[3] = lifted.base;
    dispatch(ctx, mem, lifted.base + lifted.static_entry_offset);
    return true;
}

namespace {

constexpr HandlerEntry kKamekHandlers[] = {
    {"__RedShellKamekInit", &kamek_init},
};

// ---------------------------------------------------------------- milestones

// Observers: record a milestone, then run the lifted function.
template <const char* Name, const char* Milestone>
void observe(PpcContext& ctx, Memory& mem) {
    System::get().milestone(Milestone);
    if (GuestFunction original = hle::original(Name)) original(ctx, mem);
}

constexpr char kMain[] = "main";
constexpr char kMainMilestone[] = "main() entered";
constexpr char kOsInit[] = "OSInit";
constexpr char kOsInitMilestone[] = "OSInit";
constexpr char kProlog[] = "_prolog";
constexpr char kPrologMilestone[] = "StaticR.rel _prolog running";

// EGG::SceneManager::createScene(this, int id, Scene* parent): names the game's active scene.
constexpr char kCreateScene[] = "createScene__Q23EGG12SceneManagerFiPQ23EGG5Scene";
void egg_create_scene(PpcContext& ctx, Memory& mem) {
    System::get().milestone("EGG scene " + std::to_string(static_cast<int32_t>(ctx.r[4])) + " created");
    if (GuestFunction original = hle::original(kCreateScene)) original(ctx, mem);
}

constexpr HandlerEntry kHandlers[] = {
    {"OSReport", &os_report},
    {"OSVReport", &os_vreport},
    {"OSPanic", &os_panic},
    {"OSFatal", &os_fatal},
    {"exit", &guest_exit},
    {"PPCHalt", &ppc_halt},
    {"OSResetSystem", &power_request},
    {"OSRestart", &power_request},
    {"OSReturnToMenu", &power_request},
    {"OSReturnToSetting", &power_request},
    {"__OSReturnToMenuForError", &power_request},
    {"__OSHotResetForError", &power_request},
    {"OSShutdownSystem", &power_request},
    {"__OSUnhandledException", &unhandled_exception},
    {"__OSReschedule", &unexpected},
    {"OSLoadContext", &unexpected},
    {"OSLink", &os_link},
    {"OSUnlink", &os_unlink},
    {"OSGetResetCode", &return_zero},
    {"__OSInitSram", &nothing},
    {"__OSSyncSram", &return_true},
    {"__OSInitAudioSystem", &nothing},
    {"__OSStopAudioSystem", &nothing},
    {"__OSInitMemoryProtection", &nothing},
    {"OSProtectRange", &nothing},
    {"__OSGetDIConfig", &return_zero},
    {"main", &observe<kMain, kMainMilestone>},
    {"OSInit", &observe<kOsInit, kOsInitMilestone>},
    {"_prolog", &observe<kProlog, kPrologMilestone>},
    {kCreateScene, &egg_create_scene},
};

}  // namespace

std::span<const HandlerEntry> os_system_handlers() { return kHandlers; }

std::span<const HandlerEntry> kamek_handlers() { return kKamekHandlers; }

}  // namespace redshell::hle
