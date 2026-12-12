// Riivolution XML parsing, file and folder rules, and the merged FST the DVD model and
// the guest share.
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "hle/dvd.h"
#include "redshell/riivolution.h"
#include "redshell/vfs.h"

using namespace redshell;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// / { Race/ { Course/ { castle.szs } }, rel/ { StaticR.rel } }
std::vector<uint8_t> vanilla_fst() {
    std::vector<uint8_t> fst;
    auto entry = [&fst](uint32_t type_and_name, uint32_t offset, uint32_t size) {
        for (const uint32_t word : {type_and_name, offset, size}) {
            for (int shift = 24; shift >= 0; shift -= 8) fst.push_back(static_cast<uint8_t>(word >> shift));
        }
    };
    entry(0x01000000, 0, 6);
    entry(0x01000000, 0, 4);      // Race
    entry(0x01000005, 1, 4);      // Course
    entry(0x0000000C, 0x400, 5);  // castle.szs at 0x1000
    entry(0x01000017, 0, 6);      // rel
    entry(0x0000001B, 0x800, 3);  // StaticR.rel at 0x2000
    const std::string names("Race\0Course\0castle.szs\0rel\0StaticR.rel\0", 39);
    fst.insert(fst.end(), names.begin(), names.end());
    return fst;
}

constexpr std::string_view kXml = R"(<wiidisc version="1">
  <id game="RMC"/>
  <options>
    <section name="Mod">
      <option name="Pack"><choice name="Enabled"><patch id="pack"/></choice></option>
      <option name="My Stuff"><choice name="On"><patch id="mystuff"/></choice></option>
    </section>
  </options>
  <!-- <file disc="/commented.szs" external="/Mod/UI/title.szs" create="true"/> -->
  <patch id="pack">
    <memory offset="0x80005EFC" value="0000000A"/>
    <folder external="/Mod/Tracks" disc="/Race/Course" create="true"/>
    <folder external="/Mod/Missing" disc="/Race/MissionRun" create="true"/>
    <folder external="/Mod/Quiet" disc="/Race/Course"/>
    <folder external="/Mod/Empty" disc="/patches" create="true"/>
    <file disc="/Scene/UI/Title.szs" external="/Mod/UI/title.szs" create="true"/>
    <file disc="/Race/Course/CASTLE.szs" external="/mod/ui/late.szs"/>
    <file disc="/Scene/UI/Font_K.szs" external="/Mod/UI/missing.szs" create="true"/>
    <file disc="/NotCreated.szs" external="/Mod/UI/title.szs"/>
  </patch>
  <patch id="mystuff">
    <folder external="/Mod/MyStuff" recursive="true"/>
  </patch>
</wiidisc>)";

class RiivolutionTest : public ::testing::Test {
protected:
    void SetUp() override {
        root = fs::temp_directory_path() / ("redshell-riivolution-" + std::to_string(::getpid()) + "-" +
                                            ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(root);
        write(root / "sd/riivolution/Mod.xml", kXml);
        write(root / "sd/Mod/Tracks/castle.szs", "track castle");
        write(root / "sd/Mod/Tracks/new_course.szs", "new!");
        write(root / "sd/Mod/Tracks/Sub/deep.szs", "deep");
        write(root / "sd/Mod/Quiet/quiet.szs", "not on the disc, not created");
        write(root / "sd/Mod/UI/Title.szs", "title screen");
        write(root / "sd/Mod/UI/Late.szs", "later rule wins");
        write(root / "sd/Mod/MyStuff/StaticR.rel", "my stuff");
        fs::create_directories(root / "sd/Mod/Empty");
        write(root / "disc/Race/Course/castle.szs", "disc!");
        write(root / "disc/rel/StaticR.rel", "rel");
    }
    void TearDown() override { fs::remove_all(root); }

    RiivolutionDisc apply(std::vector<RiivolutionChoice> choices = {}) {
        return apply_riivolution(root / "sd/riivolution/Mod.xml",
                                 default_riivolution_root(root / "sd/riivolution/Mod.xml"), choices, vanilla_fst());
    }

    fs::path root;
};

TEST_F(RiivolutionTest, ParsesChoices) {
    EXPECT_EQ(parse_riivolution_choice("My Stuff=On")->option, "My Stuff");
    EXPECT_EQ(parse_riivolution_choice("Pack=")->choice, "");
    EXPECT_FALSE(parse_riivolution_choice("Pack"));
    EXPECT_FALSE(parse_riivolution_choice("=On"));
    EXPECT_FALSE(parse_riivolution_choice("  =On"));
    const auto padded = parse_riivolution_choice("  My Stuff =  On ");
    ASSERT_TRUE(padded);
    EXPECT_EQ(padded->option, "My Stuff");
    EXPECT_EQ(padded->choice, "On");
    EXPECT_EQ(default_riivolution_root(root / "sd/riivolution/Mod.xml"), root / "sd");
}

TEST_F(RiivolutionTest, MergesFilesAndFoldersIntoTheFst) {
    const RiivolutionDisc disc = apply();  // Pack enabled by default, My Stuff off
    EXPECT_EQ(disc.replaced, 1u);
    EXPECT_EQ(disc.added, 3u);  // new_course.szs, Sub/deep.szs, Scene/UI/Title.szs
    ASSERT_EQ(disc.notes.size(), 2u);
    EXPECT_NE(disc.notes[0].find("/Mod/Missing"), std::string::npos);
    EXPECT_NE(disc.notes[1].find("missing.szs"), std::string::npos);

    Vfs vfs(root / "disc");
    for (const auto& [guest, host] : disc.files) vfs.map_file(guest, host);
    hle::Dvd dvd(std::move(vfs), disc.fst);
    // Existing names keep the disc's spelling; the later <file> rule replaced the folder's.
    const int32_t castle = dvd.entry_for_path("/Race/Course/castle.szs");
    ASSERT_GE(castle, 0);
    EXPECT_EQ(dvd.entry(castle)->path, "/Race/Course/castle.szs");
    EXPECT_EQ(dvd.file_size(castle), 15u);
    std::vector<uint8_t> out(5);
    ASSERT_EQ(dvd.read(castle, 0, out), 5u);
    EXPECT_EQ(std::string(out.begin(), out.end()), "later");

    const int32_t added = dvd.entry_for_path("/race/course/new_course.szs");
    const int32_t deep = dvd.entry_for_path("/Race/Course/Sub/deep.szs");
    const int32_t title = dvd.entry_for_path("/Scene/UI/Title.szs");
    for (const int32_t index : {added, deep, title}) {
        ASSERT_GE(index, 0);
        ASSERT_LT(static_cast<uint32_t>(index), dvd.fst_entry_count());  // real FST entries, not overlay extras
    }
    EXPECT_TRUE(dvd.entry(dvd.entry_for_path("/Scene"))->is_dir);
    // An empty external folder still creates its disc directory.
    ASSERT_GE(dvd.entry_for_path("/patches"), 0);
    EXPECT_TRUE(dvd.entry(dvd.entry_for_path("/patches"))->is_dir);
    EXPECT_EQ(dvd.entry_for_path("/Race/Course/quiet.szs"), -1);
    EXPECT_EQ(dvd.entry_for_path("/NotCreated.szs"), -1);
    EXPECT_EQ(dvd.entry_for_path("/Race/MissionRun"), -1);

    // Unreplaced files keep their disc offsets; replaced and added ones get distinct
    // offsets past the end of the disc, and sizes from their host files.
    const int32_t rel = dvd.entry_for_path("/rel/StaticR.rel");
    EXPECT_EQ(dvd.file_start(rel), 0x800u);
    EXPECT_EQ(dvd.entry(rel)->size_or_next, 3u);
    std::vector<uint32_t> starts;
    for (const int32_t index : {castle, added, deep, title}) {
        EXPECT_GE(dvd.file_start(index), (0x2000u + 3u) >> 2);
        EXPECT_EQ(dvd.file_start(index) % (0x8000 >> 2), 0u);
        starts.push_back(dvd.file_start(index));
    }
    std::ranges::sort(starts);
    EXPECT_EQ(std::ranges::adjacent_find(starts), starts.end());
    EXPECT_EQ(dvd.entry(added)->size_or_next, 4u);
    // The guest's DVDOpen finds the file by the start and length the FST gives it.
    EXPECT_EQ(dvd.open_file(0x80100000, dvd.file_start(title), 12), title);

    // Siblings stay in the disc's case-insensitive name order.
    EXPECT_LT(castle, added);
    EXPECT_LT(added, deep);
}

TEST_F(RiivolutionTest, OptionsSelectWhichPatchesApply) {
    const RiivolutionDisc off = apply({{"Pack", ""}});
    EXPECT_EQ(off.replaced + off.added, 0u);
    EXPECT_EQ(off.fst.size(), vanilla_fst().size());

    // A folder without a disc path replaces files of the same name anywhere.
    const RiivolutionDisc stuff = apply({{"Pack", ""}, {"my stuff", "on"}});
    ASSERT_EQ(stuff.files.size(), 1u);
    EXPECT_EQ(stuff.files[0].first, "/rel/StaticR.rel");

    EXPECT_THROW(apply({{"Pack", "Nope"}}), std::runtime_error);
    EXPECT_THROW(apply({{"Unknown", "On"}}), std::runtime_error);
    write(root / "sd/riivolution/Mod.xml", "<wiidisc><patch id=\"x\"></wiidisc>");
    EXPECT_THROW(apply(), std::runtime_error);
}

constexpr std::string_view kEdgeXml = R"(<wiidisc version="1">
  <options><section name="Mod"><option name="Pack"><choice name="On"><patch id="edge"/></choice></option></section>
  </options>
  <patch id="edge" root="/Mod">
    <savegame external="/riivolution/save/Mod" clone="true"/>
    <folder external="Sounds" disc="/Sound" create="true"/>
    <file disc="/Rooted.szs" external="UI/title.szs" create="true"/>
    <file disc="/Escaped.szs" external="UI/../../secret.szs" create="true"/>
    <file disc="/Backslash.szs" external="UI\..\..\secret.szs" create="true"/>
    <file disc="/Linked.szs" external="Link/secret.szs" create="true"/>
    <folder external="Link" disc="/Linked" create="true"/>
  </patch>
</wiidisc>)";

TEST_F(RiivolutionTest, SkipsLinksToFilesAndFoldersOutsideTheSdRoot) {
    const fs::path xml = root / "sd/riivolution/Edge.xml";
    write(xml, kEdgeXml);
    write(root / "outside/secret.szs", "outside the SD card");
    fs::create_directories(root / "sd/Mod/Sounds");
    std::error_code ec;
    fs::create_directory_symlink(root / "outside", root / "sd/Mod/Link", ec);
    if (ec == std::errc::function_not_supported || ec == std::errc::operation_not_permitted ||
        ec == std::errc::permission_denied || ec.value() == 1314) {
        GTEST_SKIP() << "Host cannot create symlinks: " << ec.message();
    }
    ASSERT_FALSE(ec) << ec.message();
    fs::create_symlink(root / "outside/secret.szs", root / "sd/Mod/Sounds/c.brstm");
    const RiivolutionDisc disc = apply_riivolution(xml, root / "sd", {}, vanilla_fst());
    ASSERT_EQ(disc.files.size(), 1u);
    EXPECT_EQ(disc.files.front().first, "/Rooted.szs");
}

TEST_F(RiivolutionTest, RootsJoinRelativePathsAndNothingLeavesTheSdRoot) {
    const fs::path xml = root / "sd/riivolution/Edge.xml";
    write(xml, kEdgeXml);
    write(root / "secret.szs", "outside the SD card");
    write(root / "outside/secret.szs", "outside the SD card");
    write(root / "sd/Mod/Sounds/a.silent", "");
    write(root / "sd/Mod/Sounds/b.brstm", "music");

    const RiivolutionDisc disc = apply_riivolution(xml, root / "sd", {}, vanilla_fst());

    // Only the rooted <file> and the folder's two regular files are mapped.
    std::vector<std::string> mapped;
    for (const auto& [guest, host] : disc.files) {
        mapped.push_back(guest);
        EXPECT_EQ(host.generic_string().find(root.generic_string() + "/sd/Mod/"), 0u) << host;
    }
    std::ranges::sort(mapped);
    EXPECT_EQ(mapped, (std::vector<std::string>{"/Rooted.szs", "/Sound/a.silent", "/Sound/b.brstm"}));
    const auto noted = [&](std::string_view text) {
        return std::ranges::any_of(disc.notes, [&](const std::string& n) { return n.find(text) != std::string::npos; });
    };
    EXPECT_TRUE(noted("savegame redirect is not applied"));
    EXPECT_TRUE(noted("/Mod/UI/../../secret.szs"));
    EXPECT_TRUE(noted("/Mod/UI\\..\\..\\secret.szs"));
    EXPECT_TRUE(noted("/Mod/Link/secret.szs"));
    EXPECT_TRUE(noted("missing external folder /Mod/Link"));

    // The empty file and the one after it get distinct starts, and each is found by its own.
    Vfs vfs(root / "disc");
    for (const auto& [guest, host] : disc.files) vfs.map_file(guest, host);
    hle::Dvd dvd(std::move(vfs), disc.fst);
    const int32_t silent = dvd.entry_for_path("/Sound/a.silent");
    const int32_t music = dvd.entry_for_path("/Sound/b.brstm");
    ASSERT_GE(silent, 0);
    ASSERT_GE(music, 0);
    EXPECT_NE(dvd.file_start(silent), dvd.file_start(music));
    EXPECT_EQ(dvd.open_file(0x80100000, dvd.file_start(silent), 0), silent);
    EXPECT_EQ(dvd.open_file(0x80100000, dvd.file_start(music), 5), music);
}

TEST(VfsMappings, ExactMappingsComeBeforeTheModAndDiscLayers) {
    const fs::path dir = fs::temp_directory_path() / ("redshell-vfs-map-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    write(dir / "disc/Race/a.szs", "disc");
    write(dir / "mod/Race/a.szs", "mod");
    write(dir / "sd/x.szs", "mapped");
    Vfs vfs(dir / "disc", dir / "mod");
    vfs.map_file("/Race/A.szs", dir / "sd/x.szs");
    const auto bytes = vfs.read_file("/race/./a.szs");
    ASSERT_TRUE(bytes);
    EXPECT_EQ(std::string(bytes->begin(), bytes->end()), "mapped");
    EXPECT_TRUE(vfs.is_overridden("/Race/a.szs"));
    fs::remove_all(dir);
}

}  // namespace
