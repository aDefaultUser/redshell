#pragma once

// Places a lifted image in guest memory and prepares the state the Wii boot
// loader (apploader + IOS) leaves behind before `__start` runs.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "redshell/guest.h"
#include "redshell/memory.h"

namespace redshell {

// Copies the DOL sections from `dol_path`, zeroes the DOL BSS, applies the manifest
// patches that fall outside REL images, and reads each REL's relocated image from
// `generated_dir` (REL images are placed by the OSLink HLE when the game links them).
// Throws std::runtime_error with a description on any mismatch.
struct LoadedImage {
    std::vector<std::vector<uint8_t>> module_images;  // parallel to layout.modules
};
LoadedImage load_guest_image(Memory& mem, const GuestLayout& layout, const std::filesystem::path& dol_path,
                             const std::filesystem::path& generated_dir);

// Top of MEM1 after boot, from high to low addresses: FST, BI2, then a block the
// runtime keeps for itself (interrupt stack and a scratch OSContext). The MEM1
// arena ends below that block.
struct BootEnvironment {
    std::string game_id;  // e.g. "RMCP01"
    uint32_t title_id_low = 0;  // game code as a big-endian word, e.g. 0x524D4350
    uint32_t fst_address = 0;
    uint32_t fst_size = 0;
    uint32_t bi2_address = 0;
    uint32_t runtime_area = 0;
    uint32_t interrupt_stack_top = 0;
    uint32_t interrupt_context = 0;
    uint32_t arena_hi = 0;
    uint32_t tv_format = 0;  // VI_PAL for a PAL disc, VI_NTSC otherwise
};

inline constexpr uint32_t kRuntimeAreaSize = 0x10000;
inline constexpr uint32_t kIosVersion = 0x00240E18;  // IOS36 revision 3608
inline constexpr uint32_t kHollywoodRevision = 0x00000011;

// Loads sys/boot.bin, sys/bi2.bin and sys/fst.bin from `sys_dir` and writes the
// low-memory OS globals (0x80000000-0x800031FF).
BootEnvironment setup_boot_environment(Memory& mem, const std::filesystem::path& sys_dir);

}  // namespace redshell
