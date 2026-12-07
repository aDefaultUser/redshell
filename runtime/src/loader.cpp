#include "redshell/loader.h"

#include <cstdio>
#include <fstream>
#include <stdexcept>

namespace redshell {
namespace {

std::vector<uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open " + path.string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string hex(uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "%08X", value);
    return text;
}

void copy_checked(Memory& mem, uint32_t address, std::span<const uint8_t> bytes, const std::string& what) {
    if (!mem.copy_in(address, bytes)) throw std::runtime_error(what + " does not fit in guest RAM at " + hex(address));
}

bool inside_module(const GuestLayout& layout, uint32_t address) {
    for (const GuestModule& module : layout.modules) {
        if (address >= module.base && address - module.base < module.size) return true;
    }
    return false;
}

uint32_t be32(const std::vector<uint8_t>& bytes, size_t offset) {
    return (uint32_t{bytes[offset]} << 24) | (uint32_t{bytes[offset + 1]} << 16) | (uint32_t{bytes[offset + 2]} << 8) |
           bytes[offset + 3];
}

}  // namespace

LoadedImage load_guest_image(Memory& mem, const GuestLayout& layout, const std::filesystem::path& dol_path,
                             const std::filesystem::path& generated_dir) {
    const std::vector<uint8_t> dol = read_file(dol_path);
    // The DOL BSS range also spans the small-data sections, so clear it before copying them.
    if (layout.bss_size != 0) {
        if (!Memory::is_mapped(layout.bss_address, layout.bss_size)) throw std::runtime_error("DOL BSS is not in RAM");
        std::fill_n(mem.host(layout.bss_address), layout.bss_size, uint8_t{0});
    }
    for (const GuestSection& section : layout.dol_sections) {
        if (uint64_t{section.file_offset} + section.size > dol.size()) {
            throw std::runtime_error(dol_path.string() + " is shorter than the lifted DOL (section at " +
                                     hex(section.address) + ")");
        }
        copy_checked(mem, section.address, std::span(dol).subspan(section.file_offset, section.size), "DOL section");
    }
    for (const GuestPatch& patch : layout.patches) {
        if (inside_module(layout, patch.address)) continue;
        if (!Memory::is_mapped(patch.address, 4)) throw std::runtime_error("patch address " + hex(patch.address) + " is not in RAM");
        mem.write32(patch.address, patch.word);
    }

    LoadedImage image;
    for (const GuestModule& module : layout.modules) {
        std::vector<uint8_t> bytes = read_file(generated_dir / module.image_file);
        if (bytes.size() != module.size || bytes.size() < 4 || be32(bytes, 0) != module.id) {
            throw std::runtime_error(std::string(module.image_file) + " does not match the lifted module " +
                                     module.name + "; re-run `redshell lift`");
        }
        image.module_images.push_back(std::move(bytes));
    }
    return image;
}

BootEnvironment setup_boot_environment(Memory& mem, const std::filesystem::path& sys_dir) {
    const std::vector<uint8_t> boot = read_file(sys_dir / "boot.bin");
    const std::vector<uint8_t> bi2 = read_file(sys_dir / "bi2.bin");
    const std::vector<uint8_t> fst = read_file(sys_dir / "fst.bin");
    // The FST, BI2 and the runtime area sit at the top of MEM1, above the OS globals and
    // the DOL; a larger FST would push them below that.
    constexpr size_t kMaxFstSize = 4u << 20;
    if (boot.size() < 0x20 || bi2.size() != 0x2000 || fst.size() < 12 || fst.size() > kMaxFstSize) {
        throw std::runtime_error("unexpected boot.bin/bi2.bin/fst.bin sizes in " + sys_dir.string());
    }
    std::fill_n(mem.host(0x80000000), 0x3200, uint8_t{0});

    BootEnvironment env;
    env.game_id.assign(boot.begin(), boot.begin() + 6);
    env.title_id_low = be32(boot, 0);
    env.fst_size = static_cast<uint32_t>(fst.size());
    constexpr uint32_t kMem1End = Memory::kMem1Base + Memory::kMem1Size;
    env.fst_address = (kMem1End - env.fst_size) & ~0x1Fu;
    env.bi2_address = env.fst_address - 0x2000;
    env.runtime_area = env.bi2_address - kRuntimeAreaSize;
    env.interrupt_context = env.runtime_area;  // 0x2C8-byte OSContext, then the stack above it
    env.interrupt_stack_top = env.bi2_address - 0x20;
    env.arena_hi = env.runtime_area;
    // The fourth character of the game code is the region; P (Europe) and its variants use PAL.
    const char region = env.game_id.size() > 3 ? env.game_id[3] : 'E';
    env.tv_format = (region == 'P' || region == 'D' || region == 'F' || region == 'X' || region == 'Y') ? 1 : 0;

    copy_checked(mem, 0x80000000, std::span(boot).first(0x20), "disc header");
    copy_checked(mem, env.fst_address, fst, "FST");
    copy_checked(mem, env.bi2_address, bi2, "BI2");
    std::fill_n(mem.host(env.runtime_area), kRuntimeAreaSize, uint8_t{0});

    // OS globals, as the boot loader leaves them (documented Wii low-memory map).
    mem.write32(0x80000020, 0x0D15EA5E);  // boot magic
    mem.write32(0x80000024, 1);           // boot info version
    mem.write32(0x80000028, Memory::kMem1Size);
    mem.write32(0x8000002C, 0x00000023);  // console type: retail Wii
    mem.write32(0x80000030, 0);           // arena lo: let OSInit use the DOL's linker value
    mem.write32(0x80000034, env.arena_hi);
    mem.write32(0x80000038, env.fst_address);
    mem.write32(0x8000003C, env.fst_size);
    mem.write32(0x800000CC, env.tv_format);
    mem.write32(0x800000EC, kMem1End);  // debug monitor location (none)
    mem.write32(0x800000F0, Memory::kMem1Size);
    mem.write32(0x800000F4, env.bi2_address);
    mem.write32(0x800000F8, 243'000'000);  // bus clock
    mem.write32(0x800000FC, 729'000'000);  // CPU clock
    mem.write32(0x80003100, Memory::kMem1Size);  // physical MEM1 size
    mem.write32(0x80003104, Memory::kMem1Size);  // simulated MEM1 size
    mem.write32(0x8000310C, 0);                  // MEM1 arena start: from the DOL
    mem.write32(0x80003110, env.arena_hi);       // MEM1 arena end
    mem.write32(0x80003118, Memory::kMem2Size);  // physical MEM2 size
    mem.write32(0x8000311C, Memory::kMem2Size);  // simulated MEM2 size
    mem.write32(0x80003120, 0x93400000);         // end of MEM2 usable by the PPC
    mem.write32(0x80003124, 0x90000800);         // MEM2 arena start
    mem.write32(0x80003128, 0x933E0000);         // MEM2 arena end
    mem.write32(0x80003130, 0x933E0000);         // IOS IPC buffer start
    mem.write32(0x80003134, 0x93400000);         // IOS IPC buffer end
    mem.write32(0x80003138, kHollywoodRevision);
    mem.write32(0x80003140, kIosVersion);
    mem.write32(0x80003144, 0x00062507);  // IOS build date
    mem.write32(0x80003180, env.title_id_low);   // game code
    mem.write8(0x80003184, 0x80);                // launched from disc
    mem.write32(0x80003188, kIosVersion);        // IOS the title requires
    return env;
}

}  // namespace redshell
