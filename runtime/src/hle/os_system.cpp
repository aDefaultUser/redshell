// OS services outside threading: debug output, fatal errors, module linking, power
// and reset requests, and the hardware leaves OSInit reaches (SRAM, memory protection,
// audio system reset), which have nothing to do without the hardware.

#include <cstring>
#include <string>

#include "hle/abi.h"
#include "hle/format.h"
#include "hle/kernel.h"
#include "hle/modules.h"
#include "hle/system.h"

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

}  // namespace redshell::hle
