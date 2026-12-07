#include <gtest/gtest.h>

#include <fstream>

#include "redshell/vfs.h"

namespace fs = std::filesystem;
using redshell::Vfs;

namespace {

void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

class VfsTest : public ::testing::Test {
protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() /
                ("redshell-vfs-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "-" +
                 ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(root_);
        write(root_ / "disc/Race/Course/castle_course.szs", "disc castle");
        write(root_ / "disc/Race/Course/beginner_course.szs", "disc beginner");
        write(root_ / "disc/rel/StaticR.rel", "rel");
        write(root_ / "mod/race/course/Castle_Course.szs", "mod castle");
        write(root_ / "mod/Race/Course/new_track.szs", "new");
    }
    void TearDown() override { fs::remove_all(root_); }
    fs::path root_;
};

}  // namespace

TEST_F(VfsTest, ModOverlayOverridesDiscFiles) {
    Vfs vfs(root_ / "disc", root_ / "mod");
    const auto castle = vfs.read_file("/Race/Course/castle_course.szs");
    ASSERT_TRUE(castle);
    EXPECT_EQ(std::string(castle->begin(), castle->end()), "mod castle");
    EXPECT_TRUE(vfs.is_overridden("/Race/Course/castle_course.szs"));
    EXPECT_FALSE(vfs.is_overridden("/Race/Course/beginner_course.szs"));
    EXPECT_EQ(vfs.file_size("/race/COURSE/beginner_course.szs"), 13u);  // case-insensitive
    EXPECT_TRUE(vfs.exists("rel/staticr.rel"));
    EXPECT_FALSE(vfs.exists("/Race/Course/missing.szs"));
}

TEST_F(VfsTest, WorksWithoutAnOverlay) {
    Vfs vfs(root_ / "disc");
    const auto castle = vfs.read_file("Race/Course/castle_course.szs");
    ASSERT_TRUE(castle);
    EXPECT_EQ(std::string(castle->begin(), castle->end()), "disc castle");
    EXPECT_FALSE(vfs.is_overridden("Race/Course/castle_course.szs"));
}

TEST_F(VfsTest, ListsMergedDirectoriesWithModShadowing) {
    Vfs vfs(root_ / "disc", root_ / "mod");
    const auto names = vfs.list_directory("/Race/Course");
    EXPECT_EQ(names, (std::vector<std::string>{"Castle_Course.szs", "beginner_course.szs", "new_track.szs"}));
}

TEST_F(VfsTest, ReadsAtOffsetsAndRejectsEscapes) {
    Vfs vfs(root_ / "disc", root_ / "mod");
    std::array<uint8_t, 4> buffer{};
    EXPECT_EQ(vfs.read("/Race/Course/beginner_course.szs", 5, buffer), 4u);
    EXPECT_EQ(std::string(buffer.begin(), buffer.end()), "begi");
    EXPECT_EQ(vfs.read("/Race/Course/beginner_course.szs", 11, buffer), 2u);
    EXPECT_FALSE(vfs.exists("../disc/rel/StaticR.rel"));
    EXPECT_FALSE(vfs.exists("/Race/../../mod/Race/Course/new_track.szs"));
}

TEST_F(VfsTest, DirectoriesAreNotReadable) {
    Vfs vfs(root_ / "disc", root_ / "mod");
    std::array<uint8_t, 4> buffer{};
    EXPECT_TRUE(vfs.exists("/Race/Course"));
    EXPECT_FALSE(vfs.read("/Race/Course", 0, buffer));
    EXPECT_FALSE(vfs.read_file("/Race/Course"));
    EXPECT_FALSE(vfs.file_size("/Race/Course"));
}
