// Guest image loading and the boot environment the Wii loader leaves behind.
#include <gtest/gtest.h>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "redshell/loader.h"

using namespace redshell;
namespace fs = std::filesystem;

namespace {

class LoaderTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir = fs::temp_directory_path() / ("redshell-loader-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        fs::create_directories(dir / "sys");
    }
    void TearDown() override { fs::remove_all(dir); }

    void write(const fs::path& path, const std::vector<uint8_t>& bytes) {
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                    static_cast<std::streamsize>(bytes.size()));
    }

    fs::path dir;
    Memory mem;
};

std::vector<uint8_t> words(std::initializer_list<uint32_t> values) {
    std::vector<uint8_t> out;
    for (const uint32_t v : values) {
        for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(v >> shift));
    }
    return out;
}

TEST_F(LoaderTest, CopiesSectionsInsideAClearedBssAndAppliesPatches) {
    std::vector<uint8_t> dol(0x100, 0);
    const auto text = words({0x38600001, 0x4E800020});  // li r3, 1; blr
    const auto data = words({0xCAFEF00D, 0x12345678});
    dol.insert(dol.end(), text.begin(), text.end());
    dol.insert(dol.end(), data.begin(), data.end());
    write(dir / "main.dol", dol);

    // The BSS range spans the data section, like .sdata inside a real DOL's BSS.
    static constexpr GuestSection kSections[] = {{0x100, 0x80004000, 8, true}, {0x108, 0x80005010, 8, false}};
    static constexpr GuestPatch kPatches[] = {{0x80004004, 0x60000000}};
    const GuestLayout layout{0x80004000, kSections, 0x80005000, 0x40, {}, kPatches, {}, {}};
    for (uint32_t a = 0x80005000; a < 0x80005040; a += 4) mem.write32(a, 0xFFFFFFFF);

    const LoadedImage image = load_guest_image(mem, layout, dir / "main.dol", dir);
    EXPECT_TRUE(image.module_images.empty());
    EXPECT_EQ(mem.read32(0x80004000), 0x38600001u);
    EXPECT_EQ(mem.read32(0x80004004), 0x60000000u);  // patched
    EXPECT_EQ(mem.read32(0x80005000), 0u);
    EXPECT_EQ(mem.read32(0x80005010), 0xCAFEF00Du);
    EXPECT_EQ(mem.read32(0x80005014), 0x12345678u);
    EXPECT_EQ(mem.read32(0x8000503C), 0u);
}

TEST_F(LoaderTest, RejectsStaleModuleImages) {
    write(dir / "main.dol", std::vector<uint8_t>(0x10, 0));
    write(dir / "StaticR.805102E0.bin", words({2, 0, 0, 0}));  // module id 2, lifted as id 1
    static constexpr GuestModule kModules[] = {
        {"StaticR", "StaticR.805102E0.bin", 1, 0x805102E0, 16, 0x809BD6E0, 0, 0, 0, 0}};
    const GuestLayout layout{0x80004000, {}, 0, 0, kModules, {}, {}, {}};
    EXPECT_THROW(load_guest_image(mem, layout, dir / "main.dol", dir), std::runtime_error);
}

TEST_F(LoaderTest, BootEnvironmentPlacesFstAndFillsLowMemory) {
    std::vector<uint8_t> boot(0x440, 0);
    const std::string id = "RMCP01";
    std::copy(id.begin(), id.end(), boot.begin());
    write(dir / "sys/boot.bin", boot);
    std::vector<uint8_t> bi2(0x2000, 0);
    bi2[0] = 0xB2;
    write(dir / "sys/bi2.bin", bi2);
    std::vector<uint8_t> fst = words({0x01000000, 0, 1});
    fst.resize(0x64, 0);
    write(dir / "sys/fst.bin", fst);

    const BootEnvironment env = setup_boot_environment(mem, dir / "sys");
    EXPECT_EQ(env.game_id, "RMCP01");
    EXPECT_EQ(env.title_id_low, 0x524D4350u);
    EXPECT_EQ(env.tv_format, 1u);  // PAL
    EXPECT_EQ(env.fst_address, (0x81800000u - 0x64u) & ~0x1Fu);
    EXPECT_EQ(env.bi2_address, env.fst_address - 0x2000);
    EXPECT_LT(env.arena_hi, env.bi2_address);
    EXPECT_LT(env.interrupt_stack_top, env.bi2_address);
    EXPECT_GT(env.interrupt_stack_top, env.interrupt_context + 0x2C8);

    EXPECT_EQ(mem.read32(0x80000000), 0x524D4350u);
    EXPECT_EQ(mem.read32(0x80000020), 0x0D15EA5Eu);
    EXPECT_EQ(mem.read32(0x80000028), 0x01800000u);
    EXPECT_EQ(mem.read32(0x80000034), env.arena_hi);
    EXPECT_EQ(mem.read32(0x80000038), env.fst_address);
    EXPECT_EQ(mem.read32(0x8000003C), 0x64u);
    EXPECT_EQ(mem.read32(0x800000CC), 1u);
    EXPECT_EQ(mem.read32(0x800000F4), env.bi2_address);
    EXPECT_EQ(mem.read32(0x800000F8), 243'000'000u);
    EXPECT_EQ(mem.read32(0x800000FC), 729'000'000u);
    EXPECT_EQ(mem.read32(0x80003140), kIosVersion);
    EXPECT_EQ(mem.read32(env.fst_address), 0x01000000u);
    EXPECT_EQ(mem.read8(env.bi2_address), 0xB2u);
}

}  // namespace
