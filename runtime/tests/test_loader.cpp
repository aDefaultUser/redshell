// Guest image loading and the boot environment the Wii loader leaves behind.
#include <gtest/gtest.h>

#include <openssl/evp.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <span>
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

// A DOL whose header lists `sections` (text first, then data) and whose body holds `body`.
std::vector<uint8_t> make_dol(std::span<const GuestSection> sections, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> dol(0x100, 0);
    const auto put = [&dol](size_t at, uint32_t value) {
        for (int i = 0; i < 4; ++i) dol[at + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
    };
    size_t text = 0, data = 7;
    for (const GuestSection& section : sections) {
        const size_t slot = section.code ? text++ : data++;
        put(4 * slot, section.file_offset);
        put(0x48 + 4 * slot, section.address);
        put(0x90 + 4 * slot, section.size);
    }
    dol.insert(dol.end(), body.begin(), body.end());
    return dol;
}

TEST_F(LoaderTest, CopiesSectionsInsideAClearedBssAndAppliesPatches) {
    std::vector<uint8_t> body = words({0x38600001, 0x4E800020});  // li r3, 1; blr
    const auto data = words({0xCAFEF00D, 0x12345678});
    body.insert(body.end(), data.begin(), data.end());

    // The BSS range spans the data section, like .sdata inside a real DOL's BSS.
    static constexpr GuestSection kSections[] = {{0x100, 0x80004000, 8, true}, {0x108, 0x80005010, 8, false}};
    write(dir / "main.dol", make_dol(kSections, body));
    // A word, and a byte patch at an odd address.
    static constexpr GuestPatch kPatches[] = {{0x80004004, 0x60000000, 4}, {0x80005015, 0xAB, 1}};
    // Low-memory patches wait for the boot environment.
    static constexpr GuestPatch kBootPatches[] = {{0x80001200, 0x01, 1}};
    const GuestLayout layout{0x80004000, kSections, 0x80005000, 0x40, {}, kPatches, {}, {}, kBootPatches};
    for (uint32_t a = 0x80005000; a < 0x80005040; a += 4) mem.write32(a, 0xFFFFFFFF);

    const LoadedImage image = load_guest_image(mem, layout, dir / "main.dol", dir);
    EXPECT_TRUE(image.module_images.empty());
    EXPECT_EQ(mem.read32(0x80004000), 0x38600001u);
    EXPECT_EQ(mem.read32(0x80004004), 0x60000000u);  // patched
    EXPECT_EQ(mem.read32(0x80005000), 0u);
    EXPECT_EQ(mem.read32(0x80005010), 0xCAFEF00Du);
    EXPECT_EQ(mem.read32(0x80005014), 0x12AB5678u);
    EXPECT_EQ(mem.read32(0x8000503C), 0u);
    EXPECT_EQ(mem.read8(0x80001200), 0u);
    apply_boot_patches(mem, layout);
    EXPECT_EQ(mem.read8(0x80001200), 1u);
}

TEST_F(LoaderTest, RejectsADolLaidOutDifferentlyFromTheLiftedOne) {
    // RMCP01 and RMCE01 both start their main text at 0x800072C0 but end it elsewhere:
    // a disc of another region than the lifted one must not boot that code.
    static constexpr GuestSection kLifted[] = {{0x100, 0x800072C0, 0x10, true}};
    static constexpr GuestSection kOtherRegion[] = {{0x100, 0x800072C0, 0x0C, true}};
    const GuestLayout layout{0x80004000, kLifted, 0, 0, {}, {}, {}, {}};
    write(dir / "main.dol", make_dol(kOtherRegion, std::vector<uint8_t>(0x10, 0)));
    try {
        load_guest_image(mem, layout, dir / "main.dol", dir);
        ADD_FAILURE() << "another region's DOL loaded";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(std::string(error.what()).find("is not the DOL that was lifted"), std::string::npos) << error.what();
    }
    EXPECT_EQ(mem.read32(0x800072C0), 0u);  // nothing was copied

    write(dir / "main.dol", std::vector<uint8_t>(0x10, 0));  // no header at all
    EXPECT_THROW(load_guest_image(mem, layout, dir / "main.dol", dir), std::runtime_error);
    write(dir / "main.dol", make_dol(kLifted, words({1, 2, 3, 4})));
    load_guest_image(mem, layout, dir / "main.dol", dir);
    EXPECT_EQ(mem.read32(0x800072CC), 4u);
}

TEST_F(LoaderTest, KamekImagesAreReadAndItsPatchesSkipped) {
    write(dir / "main.dol", std::vector<uint8_t>(0x10, 0));
    write(dir / "Code.pul.81600000.bin", words({0x4E800020, 0x81600000}));
    static constexpr GuestKamek kKamek{
        "Code.pul.81600000.bin", 0x81600000, 8, 0x100, 0x81600004, 0x81600008, 0x80242698, 0, 0x800017B0, {}};
    // A patch inside the module is part of its image file, not applied at load time.
    static constexpr GuestPatch kPatches[] = {{0x81600000, 0x60000000, 4}};
    GuestLayout layout{0x80004000, {}, 0, 0, {}, kPatches, {}, {}};
    layout.kamek = &kKamek;
    const LoadedImage image = load_guest_image(mem, layout, dir / "main.dol", dir);
    EXPECT_EQ(image.kamek_image, words({0x4E800020, 0x81600000}));
    EXPECT_EQ(mem.read32(0x81600000), 0u);

    write(dir / "Code.pul.81600000.bin", words({0x4E800020}));
    EXPECT_THROW(load_guest_image(mem, layout, dir / "main.dol", dir), std::runtime_error);
}

TEST_F(LoaderTest, WwfcPayloadsArePlacedAtTheirBaseAndTheirPatchesSkipped) {
    write(dir / "main.dol", std::vector<uint8_t>(0x10, 0));
    std::vector<uint8_t> payload = words({0x57574643, 0x81680008, 0x4E800020});
    write(dir / "payload.81680000.bin", payload);
    GuestWwfc wwfc{"payload.81680000.bin", 0x81680000, 12, 0, 8, 0x1001, {}, {}};
    unsigned int length = 0;
    ASSERT_EQ(EVP_Digest(payload.data(), payload.size(), wwfc.image_sha256, &length, EVP_sha256(), nullptr), 1);
    // A patch inside the payload is part of its image file.
    static constexpr GuestPatch kPatches[] = {{0x81680008, 0x60000000, 4}};
    GuestLayout layout{0x80004000, {}, 0, 0, {}, kPatches, {}, {}};
    layout.wwfc = &wwfc;
    load_guest_image(mem, layout, dir / "main.dol", dir);
    EXPECT_EQ(mem.read32(0x81680000), 0x57574643u);
    EXPECT_EQ(mem.read32(0x81680004), 0x81680008u);
    EXPECT_EQ(mem.read32(0x81680008), 0x4E800020u);

    // A same-size image that differs from the lifted one in a single byte is rejected.
    payload[9] ^= 0x01;
    write(dir / "payload.81680000.bin", payload);
    mem.write32(0x81680008, 0);
    try {
        load_guest_image(mem, layout, dir / "main.dol", dir);
        ADD_FAILURE() << "a modified payload image loaded";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(std::string(error.what()).find("does not match the lifted Retro WFC payload; re-run"),
                  std::string::npos)
            << error.what();
    }
    EXPECT_EQ(mem.read32(0x81680008), 0u);  // nothing was placed

    write(dir / "payload.81680000.bin", words({0x57574643}));
    EXPECT_THROW(load_guest_image(mem, layout, dir / "main.dol", dir), std::runtime_error);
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
    // The FST sits below the top 32 bytes of MEM1, which stay zero (not a vWii).
    EXPECT_EQ(env.fst_address, (0x81800000u - 0x20u - 0x64u) & ~0x1Fu);
    EXPECT_EQ(mem.read32(0x817FFFF8), 0u);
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

    // A Kamek module ends the MEM1 arena below itself, and must fit under the runtime area.
    GuestKamek kamek{"k.bin", 0x81600000, 0x77944, 0x38158, 0, 0, 0, 0, 0, {}};
    const BootEnvironment modded = setup_boot_environment(mem, dir / "sys", {}, &kamek);
    EXPECT_EQ(modded.arena_hi, 0x81600000u);
    EXPECT_EQ(mem.read32(0x80000034), 0x81600000u);
    EXPECT_EQ(mem.read32(0x80003110), 0x81600000u);
    kamek.base = 0x81780000;
    EXPECT_THROW(setup_boot_environment(mem, dir / "sys", {}, &kamek), std::runtime_error);
    // A module the guest heap allocates at boot leaves the arena alone.
    kamek.base = 0x803992E0;
    kamek.heap = 0x802A40A4;
    EXPECT_EQ(setup_boot_environment(mem, dir / "sys", {}, &kamek).arena_hi, env.arena_hi);

    // A WWFC payload also ends the arena below itself, clear of the runtime area and of a
    // statically placed Kamek module.
    GuestWwfc wwfc{"p.bin", 0x81680000, 0x7140, 0xC94, 0x43F0, 0x1001, {}, {}};
    EXPECT_EQ(setup_boot_environment(mem, dir / "sys", {}, nullptr, &wwfc).arena_hi, 0x81680000u);
    EXPECT_EQ(mem.read32(0x80003110), 0x81680000u);
    EXPECT_EQ(setup_boot_environment(mem, dir / "sys", {}, &kamek, &wwfc).arena_hi, 0x81680000u);  // heap Kamek
    kamek = {"k.bin", 0x81600000, 0x77944, 0x38158, 0, 0, 0, 0, 0, {}};
    EXPECT_THROW(setup_boot_environment(mem, dir / "sys", {}, &kamek, &wwfc), std::runtime_error);
    kamek.base = 0x81500000;
    EXPECT_EQ(setup_boot_environment(mem, dir / "sys", {}, &kamek, &wwfc).arena_hi, 0x81500000u);
    for (const uint32_t base : {0x80000000u, env.runtime_area - 0x7000u}) {
        wwfc.base = base;
        EXPECT_THROW(setup_boot_environment(mem, dir / "sys", {}, nullptr, &wwfc), std::runtime_error) << base;
    }

    // A merged FST replaces sys/fst.bin.
    std::vector<uint8_t> merged = words({0x01000000, 0, 1});
    merged.resize(0x100, 0);
    EXPECT_EQ(setup_boot_environment(mem, dir / "sys", merged).fst_size, 0x100u);
}

}  // namespace
