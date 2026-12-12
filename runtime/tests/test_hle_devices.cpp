// Device models behind the HLE: the FST-backed DVD, the sandboxed NAND, SC
// settings, OSReport formatting and the checked-in HLE import list.
#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <unistd.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "gx/fifo.h"
#include "hle/abi.h"
#include "hle/ax_mixer.h"
#include "hle/console.h"
#include "hle/dvd.h"
#include "hle/format.h"
#include "hle/modules.h"
#include "hle/nand.h"
#include "hle/system.h"
#include "hle/wc24.h"
#include "redshell/dispatch.h"
#include "redshell/guest.h"
#include "redshell/hooks.h"
#include "redshell/input.h"

using namespace redshell;
using namespace redshell::hle;
namespace fs = std::filesystem;

namespace {

class TempDir {
public:
    TempDir() {
        path_ = fs::temp_directory_path() / ("redshell-test-" + std::to_string(::getpid()) + "-" +
                                             std::to_string(counter_++));
        fs::remove_all(path_);
        fs::create_directories(path_);
    }
    ~TempDir() { fs::remove_all(path_); }
    const fs::path& path() const { return path_; }

private:
    static inline int counter_ = 0;
    fs::path path_;
};

void write_file(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// A minimal FST: / { a.bin, Dir/ { b.txt } }.
std::vector<uint8_t> make_fst() {
    const std::string names("a.bin\0Dir\0b.txt\0", 16);
    std::vector<uint8_t> fst;
    auto entry = [&fst](uint32_t type_and_name, uint32_t offset, uint32_t size) {
        for (const uint32_t word : {type_and_name, offset, size}) {
            for (int shift = 24; shift >= 0; shift -= 8) fst.push_back(static_cast<uint8_t>(word >> shift));
        }
    };
    entry(0x01000000, 0, 4);           // root, 4 entries
    entry(0x00000000, 0x1000, 5);      // a.bin
    entry(0x01000006, 0, 4);           // Dir, parent 0, ends at 4
    entry(0x0000000A, 0x2000, 7);      // Dir/b.txt
    fst.insert(fst.end(), names.begin(), names.end());
    return fst;
}

TEST(HleDvd, ResolvesFstPathsCaseInsensitivelyAndRelativeToTheCurrentDirectory) {
    TempDir dir;
    write_file(dir.path() / "files/a.bin", "hello");
    write_file(dir.path() / "files/Dir/b.txt", "content");
    Dvd dvd(Vfs(dir.path() / "files"), make_fst());

    EXPECT_EQ(dvd.entry_for_path("/a.bin"), 1);
    EXPECT_EQ(dvd.entry_for_path("A.BIN"), 1);
    EXPECT_EQ(dvd.entry_for_path("/dir/B.TXT"), 3);
    EXPECT_EQ(dvd.entry_for_path("/Dir/./../a.bin"), 1);
    EXPECT_EQ(dvd.entry_for_path("/missing.bin"), -1);
    ASSERT_TRUE(dvd.entry(2)->is_dir);

    ASSERT_TRUE(dvd.change_dir("Dir"));
    EXPECT_EQ(dvd.entry_for_path("b.txt"), 3);
    EXPECT_EQ(dvd.entry_for_path("../a.bin"), 1);

    std::vector<uint8_t> out(16);
    ASSERT_EQ(dvd.read(3, 2, out), 5u);
    EXPECT_EQ(std::string(out.begin(), out.begin() + 5), "ntent");
    EXPECT_EQ(dvd.read(3, 7, out), 0u);
}

TEST(HleDvd, ModOverlayReplacesAndAddsFiles) {
    TempDir dir;
    write_file(dir.path() / "files/a.bin", "hello");
    write_file(dir.path() / "files/Dir/b.txt", "content");
    write_file(dir.path() / "mod/a.bin", "modded!");
    write_file(dir.path() / "mod/Dir/new.bin", "fresh");
    Dvd dvd(Vfs(dir.path() / "files", dir.path() / "mod"), make_fst());

    EXPECT_EQ(dvd.file_size(1), 7u);
    std::vector<uint8_t> out(7);
    ASSERT_EQ(dvd.read(1, 0, out), 7u);
    EXPECT_EQ(std::string(out.begin(), out.end()), "modded!");

    const int32_t added = dvd.entry_for_path("/Dir/new.bin");
    ASSERT_GE(added, static_cast<int32_t>(dvd.fst_entry_count()));
    EXPECT_EQ(dvd.file_size(added), 5u);
    EXPECT_EQ(dvd.entry_for_path("/dir/NEW.bin"), added);
}

TEST(HleDvd, IdentifiesACopiedFileInfoByItsStartAndLength) {
    TempDir dir;
    write_file(dir.path() / "files/a.bin", "hello");
    write_file(dir.path() / "files/Dir/b.txt", "content");
    write_file(dir.path() / "mod/x.bin", "xxxxx");
    write_file(dir.path() / "mod/y.bin", "yyyyy");
    Dvd dvd(Vfs(dir.path() / "files", dir.path() / "mod"), make_fst());
    const int32_t x = dvd.entry_for_path("/x.bin"), y = dvd.entry_for_path("/y.bin");
    dvd.open_files()[0x80100000] = 1;
    dvd.open_files()[0x80100040] = 3;
    dvd.open_files()[0x80100080] = x;
    dvd.open_files()[0x801000C0] = y;

    EXPECT_EQ(dvd.open_file(0x80100040, 0, 0), 3);  // the block it was opened in
    EXPECT_EQ(dvd.open_file(0x80200000, 0x1000, 5), 1);
    EXPECT_EQ(dvd.open_file(0x80200000, 0x2000, 7), 3);
    EXPECT_EQ(dvd.open_file(0x80200000, 0x2000, 5), std::nullopt);
    // Overlay-only files of the same size still have distinct starts.
    EXPECT_NE(dvd.file_start(x), dvd.file_start(y));
    EXPECT_EQ(dvd.open_file(0x80200000, dvd.file_start(y), 5), y);
    // A stale, never-closed block that now holds a copy of another open file's fields
    // is that other file.
    EXPECT_EQ(dvd.open_file(0x80100000, 0x2000, 7), 3);
    EXPECT_EQ(dvd.open_file(0x80100000, 0x1000, 5), 1);
    EXPECT_EQ(dvd.file_start(-1), 0u);
    EXPECT_EQ(dvd.file_start(1000), 0u);
}

TEST(HleDvd, AnEmptyFileSharingAStartDoesNotHideTheNextFile) {
    // / { e.silent (empty), f.bin }, both stored at 0x1000.
    const std::string names("e.silent\0f.bin\0", 15);
    std::vector<uint8_t> fst;
    for (const uint32_t word : {0x01000000u, 0u, 3u, 0u, 0x1000u, 0u, 9u, 0x1000u, 5u}) {
        for (int shift = 24; shift >= 0; shift -= 8) fst.push_back(static_cast<uint8_t>(word >> shift));
    }
    fst.insert(fst.end(), names.begin(), names.end());
    TempDir dir;
    write_file(dir.path() / "files/e.silent", "");
    write_file(dir.path() / "files/f.bin", "fffff");
    Dvd dvd(Vfs(dir.path() / "files"), fst);

    EXPECT_EQ(dvd.open_file(0x80200000, 0x1000, 5), 2);
    EXPECT_EQ(dvd.open_file(0x80200000, 0x1000, 0), 1);
    EXPECT_EQ(dvd.open_file(0x80200000, 0x1000, 3), std::nullopt);
}

TEST(HleNand, KeepsTheTitleDataDirectoryInsideTheSandbox) {
    TempDir dir;
    Nand nand(dir.path(), 0x524D4350);
    EXPECT_EQ(nand.home_dir(), "/title/00010004/524d4350/data");
    EXPECT_FALSE(nand.absolute("/../../etc/passwd").has_value());
    EXPECT_FALSE(nand.absolute("../../../../../outside").has_value());

    EXPECT_EQ(nand.open("rksys.dat", Nand::kAccessRead), Nand::kNoExists);
    ASSERT_EQ(nand.create("rksys.dat"), Nand::kOk);
    EXPECT_EQ(nand.create("rksys.dat"), Nand::kExists);
    EXPECT_TRUE(fs::is_regular_file(dir.path() / "title/00010004/524d4350/data/rksys.dat"));

    const int32_t writer = nand.open("rksys.dat", Nand::kAccessWrite);
    ASSERT_GE(writer, 0);
    const std::string data = "RKSD0006";
    EXPECT_EQ(nand.write(writer, std::span(reinterpret_cast<const uint8_t*>(data.data()), data.size())), 8);
    EXPECT_EQ(nand.close(writer), Nand::kOk);

    const int32_t reader = nand.open("/title/00010004/524d4350/data/rksys.dat", Nand::kAccessRead);
    ASSERT_GE(reader, 0);
    uint32_t length = 0;
    ASSERT_EQ(nand.length(reader, &length), Nand::kOk);
    EXPECT_EQ(length, 8u);
    EXPECT_EQ(nand.seek(reader, 4, 0), 4);
    std::vector<uint8_t> out(8);
    EXPECT_EQ(nand.read(reader, out), 4);
    EXPECT_EQ(std::string(out.begin(), out.begin() + 4), "0006");
    EXPECT_EQ(nand.write(reader, std::span<const uint8_t>(out)), Nand::kAccess);
    EXPECT_EQ(nand.close(reader), Nand::kOk);

    uint8_t type = 0;
    ASSERT_EQ(nand.type(nand.home_dir(), &type), Nand::kOk);
    EXPECT_EQ(type, Nand::kTypeDir);
    EXPECT_EQ(nand.remove("rksys.dat"), Nand::kOk);
    EXPECT_EQ(nand.type("rksys.dat", &type), Nand::kNoExists);
}

std::span<const uint8_t> bytes(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

TEST(HleNand, DescriptorsStartAtOneSoAZeroedFileInfoIsNeverOpen) {
    TempDir dir;
    Nand nand(dir.path(), 0x524D4350);
    ASSERT_EQ(nand.create("save.dat"), Nand::kOk);
    EXPECT_EQ(nand.open("save.dat", Nand::kAccessRead), 1);
    uint32_t length = 0;
    EXPECT_EQ(nand.length(0, &length), Nand::kInvalid);
    EXPECT_EQ(nand.close(0), Nand::kInvalid);
}

TEST(HleNand, RejectsPathsLongerThanTheNandLimit) {
    TempDir dir;
    Nand nand(dir.path(), 0x524D4350);
    const std::string longest = "/" + std::string(Nand::kMaxPath - 2, 'a');  // 63 bytes + terminator
    EXPECT_EQ(nand.create(longest), Nand::kOk);
    EXPECT_EQ(nand.create(longest + "b"), Nand::kInvalid);
    // Relative paths count once joined with the current directory.
    EXPECT_EQ(nand.create(std::string(40, 'c')), Nand::kInvalid);
}

TEST(HleNand, RenameTakesAFullPathAndMoveTakesADirectory) {
    TempDir dir;
    Nand nand(dir.path(), 0x524D4350);
    ASSERT_EQ(nand.create("a.dat"), Nand::kOk);
    const int32_t writer = nand.open("a.dat", Nand::kAccessWrite);
    ASSERT_GT(writer, 0);
    ASSERT_EQ(nand.write(writer, bytes("RKSD0006")), 8);

    // ISFS_Rename: the destination names the file itself, in any existing directory.
    EXPECT_EQ(nand.rename("a.dat", "/tmp/b.dat"), Nand::kOk);
    uint8_t type = 0;
    EXPECT_EQ(nand.type("a.dat", &type), Nand::kNoExists);
    ASSERT_EQ(nand.type("/tmp/b.dat", &type), Nand::kOk);
    EXPECT_EQ(type, Nand::kTypeFile);
    // The open descriptor follows the file.
    uint32_t length = 0;
    ASSERT_EQ(nand.length(writer, &length), Nand::kOk);
    EXPECT_EQ(length, 8u);
    EXPECT_EQ(nand.close(writer), Nand::kOk);

    ASSERT_EQ(nand.create("c.dat"), Nand::kOk);
    EXPECT_EQ(nand.rename("c.dat", "/tmp/b.dat"), Nand::kExists);
    EXPECT_EQ(nand.rename("c.dat", "/missing/c.dat"), Nand::kNoExists);
    EXPECT_EQ(nand.rename("/", "/tmp/root"), Nand::kInvalid);
    EXPECT_EQ(nand.rename("/tmp", "/tmp/inside"), Nand::kInvalid);

    // NANDMove: the destination is a directory that must exist; the name is kept.
    EXPECT_EQ(nand.move("/", "/tmp"), Nand::kInvalid);
    EXPECT_EQ(nand.move("c.dat", "/missing"), Nand::kNoExists);
    EXPECT_EQ(nand.move("c.dat", "/tmp/b.dat"), Nand::kNoExists);  // a file, not a directory
    EXPECT_EQ(nand.move("/tmp/b.dat", nand.home_dir()), Nand::kOk);
    EXPECT_EQ(nand.type("b.dat", &type), Nand::kOk);
    EXPECT_TRUE(fs::is_directory(dir.path() / "tmp"));
}

TEST(HleNand, NeverFollowsSymbolicLinksInsideTheSandbox) {
    TempDir dir;
    TempDir outside;
    write_file(outside.path() / "secret.txt", "secret");
    Nand nand(dir.path(), 0x524D4350);
    const fs::path data = dir.path() / "title/00010004/524d4350/data";
    std::error_code ec;
    fs::create_symlink(outside.path() / "secret.txt", data / "link.dat", ec);
    if (ec == std::errc::function_not_supported || ec == std::errc::operation_not_permitted ||
        ec == std::errc::permission_denied || ec.value() == 1314) {
        GTEST_SKIP() << "Host cannot create symlinks: " << ec.message();
    }
    ASSERT_FALSE(ec) << ec.message();
    fs::create_directory_symlink(outside.path(), data / "linkdir");

    uint8_t type = 0;
    EXPECT_EQ(nand.open("link.dat", Nand::kAccessRead), Nand::kAccess);
    EXPECT_EQ(nand.open("linkdir/secret.txt", Nand::kAccessRead), Nand::kAccess);
    EXPECT_EQ(nand.type("link.dat", &type), Nand::kAccess);
    EXPECT_EQ(nand.type("linkdir/secret.txt", &type), Nand::kAccess);
    EXPECT_EQ(nand.create("link.dat"), Nand::kAccess);
    EXPECT_EQ(nand.create("linkdir/new.txt"), Nand::kAccess);
    EXPECT_EQ(nand.create_dir("linkdir/sub"), Nand::kAccess);
    EXPECT_EQ(nand.remove("link.dat"), Nand::kAccess);
    EXPECT_EQ(nand.remove("linkdir/secret.txt"), Nand::kAccess);
    EXPECT_EQ(nand.rename("linkdir/secret.txt", "stolen.txt"), Nand::kAccess);
    ASSERT_EQ(nand.create("mine.dat"), Nand::kOk);
    EXPECT_EQ(nand.move("mine.dat", "linkdir"), Nand::kAccess);
    EXPECT_EQ(nand.rename("mine.dat", "link.dat"), Nand::kAccess);
    EXPECT_EQ(nand.change_dir("linkdir"), Nand::kNoExists);

    EXPECT_TRUE(fs::is_regular_file(outside.path() / "secret.txt"));
    EXPECT_FALSE(fs::exists(outside.path() / "new.txt"));
    EXPECT_FALSE(fs::exists(outside.path() / "mine.dat"));
}

TEST(HleNand, RemovingADirectoryNeverDescendsIntoALinkedDirectory) {
    TempDir dir;
    TempDir outside;
    write_file(outside.path() / "keep.txt", "keep");
    Nand nand(dir.path(), 0x524D4350);
    ASSERT_EQ(nand.create_dir("victim"), Nand::kOk);
    std::error_code ec;
    fs::create_directory_symlink(outside.path(), dir.path() / "title/00010004/524d4350/data/victim/link", ec);
    if (ec == std::errc::function_not_supported || ec == std::errc::operation_not_permitted ||
        ec == std::errc::permission_denied || ec.value() == 1314) {
        GTEST_SKIP() << "Host cannot create symlinks: " << ec.message();
    }
    ASSERT_FALSE(ec) << ec.message();

    EXPECT_EQ(nand.remove("victim"), Nand::kOk);
    uint8_t type = 0;
    EXPECT_EQ(nand.type("victim", &type), Nand::kNoExists);
    EXPECT_TRUE(fs::is_regular_file(outside.path() / "keep.txt"));
}

TEST(HleNand, BackslashesColonsAndDotsAreNameCharactersNotHostPathSyntax) {
    TempDir dir;
    Nand nand(dir.path(), 0x524D4350);
    for (const char* name : {"..\\..\\escape.dat", "C:evil.dat", "trailing.", "NUL", "100%"}) {
        SCOPED_TRACE(name);
        const std::string path = std::string("/tmp/") + name;
        ASSERT_EQ(nand.create(path), Nand::kOk);
        const int32_t fd = nand.open(path, Nand::kAccessWrite);
        ASSERT_GT(fd, 0);
        EXPECT_EQ(nand.write(fd, bytes("data")), 4);
        EXPECT_EQ(nand.close(fd), Nand::kOk);
        EXPECT_TRUE(fs::is_regular_file(nand.host_path(path)));
    }
    std::vector<std::string> names;
    ASSERT_EQ(nand.read_dir("/tmp", &names), Nand::kOk);
    EXPECT_EQ(names, (std::vector<std::string>{"..\\..\\escape.dat", "100%", "C:evil.dat", "NUL", "trailing."}));
    EXPECT_FALSE(fs::exists(dir.path() / "escape.dat"));
    EXPECT_FALSE(fs::exists(dir.path().parent_path() / "escape.dat"));
    EXPECT_FALSE(fs::exists(dir.path() / "trailing"));
}

TEST(HleNand, WindowsHostNamesEscapeHostSyntaxOneToOne) {
    EXPECT_EQ(escape_windows_name("rksys.dat"), "rksys.dat");
    EXPECT_EQ(escape_windows_name("a:b"), "a%3Ab");
    EXPECT_EQ(escape_windows_name("..\\x"), "..%5Cx");
    EXPECT_EQ(escape_windows_name("100%"), "100%25");
    EXPECT_EQ(escape_windows_name("end."), "end%2E");
    EXPECT_EQ(escape_windows_name("end "), "end%20");
    EXPECT_EQ(escape_windows_name("CON"), "%43ON");
    EXPECT_EQ(escape_windows_name("nul.txt"), "%6Eul.txt");
    EXPECT_EQ(escape_windows_name("Com1 .x"), "%43om1 .x");
    EXPECT_EQ(escape_windows_name("CONSOLE"), "CONSOLE");
    EXPECT_EQ(escape_windows_name("\xE9t\x01"), "%E9t%01");

    for (const char* guest : {"rksys.dat", "a:b", "100%", "end.", "CON", "nul.txt", "\xE9t\x01"}) {
        EXPECT_EQ(unescape_windows_name(escape_windows_name(guest)), guest);
    }
    EXPECT_EQ(unescape_windows_name("%41BC"), std::nullopt);  // not the canonical spelling of "ABC"
    EXPECT_EQ(unescape_windows_name("a%3a"), std::nullopt);   // hex digits are uppercase
    EXPECT_EQ(unescape_windows_name("a%3"), std::nullopt);
    EXPECT_EQ(unescape_windows_name("a%00"), std::nullopt);
    EXPECT_EQ(unescape_windows_name("CON"), std::nullopt);  // a device, which no guest name maps to
    EXPECT_EQ(unescape_windows_name("end."), std::nullopt);
}

Handler handler(const char* name) {
    for (auto table : {os_thread_handlers(), os_system_handlers(), dvd_handlers(), nand_handlers(), ios_handlers(),
                       vi_handlers(), gx_handlers(), audio_handlers(), input_handlers(), kamek_handlers()}) {
        for (const HandlerEntry& entry : table) {
            if (std::strcmp(entry.name, name) == 0) return entry.handler;
        }
    }
    return nullptr;
}

TEST(HleSc, ReportsEuropeanEnglishStereoDefaults) {
    Memory mem;
    PpcContext ctx;
    const std::pair<const char*, uint32_t> expected[] = {
        {"SCGetLanguage", 1}, {"SCGetSoundMode", 1}, {"SCGetProductArea", 2}, {"SCGetAspectRatio", 0},
        {"SCGetEuRgb60Mode", 0},
    };
    for (const auto& [name, value] : expected) {
        const Handler h = handler(name);
        ASSERT_NE(h, nullptr) << name;
        ctx.r[3] = 0xFFFFFFFF;
        h(ctx, mem);
        EXPECT_EQ(ctx.r[3], value) << name;
    }
}

TEST(HleFormat, FollowsTheEabiVarargsRules) {
    Memory mem;
    PpcContext ctx;
    mem.write32(0x80100000, 0x68690000);  // "hi"
    ctx.r[4] = static_cast<uint32_t>(-42);
    ctx.r[5] = 0x80100000;
    // The 64-bit argument would start at r6; pairs are aligned, so r6 is skipped for r7:r8.
    ctx.r[7] = 0x00000001;
    ctx.r[8] = 0x00000002;
    ctx.r[9] = 0xBEEF;
    ctx.f[1].ps0 = 1.5;
    GuestArgs args = GuestArgs::from_call(ctx, mem, 4);
    EXPECT_EQ(format_guest(mem, "%d %s %llx %04x %.2f%%", args), "-42 hi 100000002 beef 1.50%");
}

TEST(HleFormat, SanitizesStarFieldsAndFlagsLikeTheCLibrary) {
    Memory mem;
    PpcContext ctx;
    mem.write32(0x80100000, 0x68656C6C);  // "hello"
    mem.write32(0x80100004, 0x6F000000);
    ctx.r[1] = 0x80200000;
    ctx.r[4] = static_cast<uint32_t>(-1);  // negative "*" precision: as if omitted
    ctx.r[5] = 0x80100000;
    ctx.r[6] = static_cast<uint32_t>(-5);  // negative "*" width: left-justified, width 5
    ctx.r[7] = 42;
    ctx.r[8] = 'A';
    ctx.r[9] = 7;
    ctx.r[10] = 0x80100000;
    const auto format = [&](const char* text) {
        GuestArgs args = GuestArgs::from_call(ctx, mem, 4);
        return format_guest(mem, text, args);
    };
    EXPECT_EQ(format("[%.*s][%*d][%0c][%+u][%#s]"), "[hello][42   ][A][7][hello]");

    // Huge widths are clamped instead of overflowing the conversion buffer.
    ctx.r[4] = 1;
    EXPECT_EQ(format("%99999d").size(), 256u);
    ctx.r[4] = static_cast<uint32_t>(INT32_MIN);
    ctx.r[5] = 9;
    EXPECT_EQ(format("%*d|"), std::string("9") + std::string(255, ' ') + "|");

    // "q" is a 64-bit length; an unknown conversion is copied as written.
    ctx.r[4] = 0;
    ctx.r[5] = 0x00000001;
    ctx.r[6] = 0x00000000;
    EXPECT_EQ(format("%qx %y"), "100000000 %y");
}

TEST(HleFormat, ShortLengthModifiersNarrowIntegers) {
    Memory mem;
    PpcContext ctx;
    ctx.r[3] = 0xFFFF;
    ctx.r[4] = 0x12345;
    ctx.r[5] = 0x1FF;
    ctx.r[6] = 0x180;
    GuestArgs args = GuestArgs::from_call(ctx, mem, 3);
    EXPECT_EQ(format_guest(mem, "%hd %hx %hhu %hhd", args), "-1 2345 255 -128");
}

TEST(HleFormat, ANullStackPointerHasNoOverflowArguments) {
    Memory mem;
    PpcContext ctx;
    // Physical low memory aliases these: a null overflow area must never advance onto them.
    mem.write32(0x80000004, 0x1111);
    mem.write32(0x80000008, 1234);
    mem.write32(0x8000000C, 0x2222);
    for (uint32_t reg = 3; reg <= 10; ++reg) ctx.r[reg] = reg;
    for (const uint32_t sp : {0u, 0xFFFFFFFCu}) {
        ctx.r[1] = sp;
        GuestArgs args = GuestArgs::from_call(ctx, mem, 3);
        EXPECT_EQ(format_guest(mem, "%d %d %d %d %d %d %d %d %d %d %llx %d", args), "3 4 5 6 7 8 9 10 0 0 0 0")
            << std::hex << sp;
    }
}

TEST(HleFormat, UnmappedVaListsReadAsZero) {
    Memory mem;
    for (const uint32_t va_list : {0u, 0x70000000u}) {
        GuestArgs args = GuestArgs::from_va_list(mem, va_list);
        EXPECT_EQ(format_guest(mem, "%d %x %s|%.1f", args), "0 0 |0.0") << std::hex << va_list;
    }
    // A readable va_list whose save and overflow areas are not.
    mem.write8(0x80100100, 0);
    mem.write8(0x80100101, 0);
    mem.write32(0x80100104, 0x70000000);
    mem.write32(0x80100108, 0x70000000);
    GuestArgs args = GuestArgs::from_va_list(mem, 0x80100100);
    EXPECT_EQ(format_guest(mem, "%d %d %d %d %d %d %d %d %d %llx %.1f", args), "0 0 0 0 0 0 0 0 0 0 0.0");
}

// A System over a temporary disc (the minimal FST) and NAND, without a lifted image.
class HleSystem : public ::testing::Test {
protected:
    void SetUp() override {
        write_file(dir.path() / "extracted/files/a.bin", "hello");
        write_file(dir.path() / "extracted/files/Dir/b.txt", "content");
        const std::vector<uint8_t> fst = make_fst();
        write_file(dir.path() / "extracted/sys/fst.bin", std::string(fst.begin(), fst.end()));
        env.title_id_low = 0x524D4350;
        options.extracted = dir.path() / "extracted";
        options.nand_dir = dir.path() / "nand";
    }

    std::unique_ptr<System> make_system() { return std::make_unique<System>(mem, layout, LoadedImage{}, env, options); }

    void call(const char* name, std::initializer_list<uint32_t> args) {
        uint32_t reg = 3;
        for (const uint32_t arg : args) ctx.r[reg++] = arg;
        const Handler h = handler(name);
        ASSERT_NE(h, nullptr) << name;
        h(ctx, mem);
    }

    TempDir dir;
    Memory mem;
    PpcContext ctx;
    GuestLayout layout{};
    BootEnvironment env;
    System::Options options;
};

TEST_F(HleSystem, DeviceStateDoesNotOutliveItsSystem) {
    constexpr uint32_t kPath = 0x80100000, kInfo = 0x80100100, kBuffer = 0x80100200, kDevice = 0x80100300;
    mem.write32(kPath, 0x2F612E62);  // "/a.bin"
    mem.write32(kPath + 4, 0x696E0000);
    mem.write32(kDevice, 0x2F646576);  // "/dev/es"
    mem.write32(kDevice + 4, 0x2F657300);
    {
        auto system = make_system();
        call("DVDOpen", {kPath, kInfo});
        ASSERT_EQ(ctx.r[3], 1u);
        call("DVDReadPrio", {kInfo, kBuffer, 5, 0, 2});
        EXPECT_EQ(ctx.r[3], 5u);
        call("IOS_Open", {kDevice, 0});
        EXPECT_EQ(ctx.r[3], 3u);
    }
    auto system = make_system();
    // The DVDFileInfo was opened under the previous System, which this one does not
    // remember; it still names a file by its disc position, as it would for the drive.
    EXPECT_TRUE(system->dvd().open_files().empty());
    call("DVDReadPrio", {kInfo, kBuffer, 5, 0, 2});
    EXPECT_EQ(ctx.r[3], 5u);
    mem.write32(kInfo + 0x30, 0x7777);  // a start no FST file has
    call("DVDReadPrio", {kInfo, kBuffer, 5, 0, 2});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -1);
    // IOS descriptors start over, and the old one is not open here.
    call("IOS_Close", {3});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -4);
    call("IOS_Open", {kDevice, 0});
    EXPECT_EQ(ctx.r[3], 3u);
}

TEST_F(HleSystem, VideoSettingsFollowTheOptions) {
    {
        auto system = make_system();  // the defaults: 50 Hz, interlaced, 4:3
        for (const char* name : {"SCGetEuRgb60Mode", "SCGetProgressiveMode", "SCGetAspectRatio"}) {
            call(name, {});
            EXPECT_EQ(ctx.r[3], 0u) << name;
        }
    }
    options.pal60 = true;
    options.widescreen = true;
    auto system = make_system();
    for (const char* name : {"SCGetEuRgb60Mode", "SCGetAspectRatio"}) {
        call(name, {});
        EXPECT_EQ(ctx.r[3], 1u) << name;
    }
    // 480p is its own setting, independent of 60 Hz: still interlaced.
    call("SCGetProgressiveMode", {});
    EXPECT_EQ(ctx.r[3], 0u);
}

// NW4R's DvdFileStream (which loads sound groups from the .brsar) copies the
// DVDFileInfo it was given and reads through the copy.
TEST_F(HleSystem, DvdReadsThroughACopyOfAnOpenFileInfo) {
    constexpr uint32_t kPath = 0x80100000, kInfo = 0x80100100, kCopy = 0x80100200, kBuffer = 0x80100300;
    mem.copy_in(kPath, bytes(std::string_view("/Dir/b.txt\0", 11)));
    auto system = make_system();
    call("DVDOpen", {kPath, kInfo});
    ASSERT_EQ(ctx.r[3], 1u);
    for (uint32_t i = 0; i < 0x3C; i += 4) mem.write32(kCopy + i, mem.read32(kInfo + i));

    call("DVDReadPrio", {kCopy, kBuffer, 4, 3, 2});
    ASSERT_EQ(ctx.r[3], 4u);
    std::string text(4, '\0');
    for (uint32_t i = 0; i < 4; ++i) text[i] = static_cast<char>(mem.read8(kBuffer + i));
    EXPECT_EQ(text, "tent");

    // A block whose length does not match the file at its start names no file.
    mem.write32(kCopy + 0x34, 6);
    call("DVDReadPrio", {kCopy, kBuffer, 4, 3, 2});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -1);
}

// Blocks the guest's own DVDOpen fills from the FST in RAM (a mod hooking DVDOpen runs
// the native function) are found by their start. Reads past the end of the file stop
// there, including unaligned final chunks.
TEST_F(HleSystem, DvdReadsBlocksFilledFromTheFst) {
    constexpr uint32_t kInfo = 0x80100100, kBuffer = 0x80100300;
    auto system = make_system();
    fill(mem, kInfo, 0x3C, 0);
    mem.write32(kInfo + 0x30, 0x2000);  // Dir/b.txt: start and length as the FST stores them
    mem.write32(kInfo + 0x34, 7);
    fill(mem, kBuffer, 64, 0xEE);
    call("DVDReadPrio", {kInfo, kBuffer, 32, 0, 2});
    ASSERT_EQ(ctx.r[3], 7u);
    EXPECT_EQ(mem.read8(kBuffer + 6), static_cast<uint8_t>('t'));
    EXPECT_EQ(mem.read8(kBuffer + 7), 0xEEu);
    call("DVDReadPrio", {kInfo, kBuffer, 3, 4, 2});
    EXPECT_EQ(ctx.r[3], 3u);
    EXPECT_EQ(mem.read8(kBuffer), static_cast<uint8_t>('e'));
}

TEST_F(HleSystem, IosFsRenameMovesAFileToAFullPath) {
    constexpr uint32_t kFs = 0x80100000, kRequest = 0x80100100;
    const std::string fs_path("/dev/fs\0", 8);
    mem.copy_in(kFs, bytes(fs_path));
    auto system = make_system();
    ASSERT_EQ(system->nand().create("/tmp/old.dat"), Nand::kOk);
    const std::string from = "/tmp/old.dat", to = system->nand().home_dir() + "/new.dat";
    fill(mem, kRequest, 128, 0);
    mem.copy_in(kRequest, bytes(from));
    mem.copy_in(kRequest + 64, bytes(to));
    call("IOS_Open", {kFs, 0});
    const uint32_t fd = ctx.r[3];
    call("IOS_Ioctl", {fd, 8, kRequest, 128, 0, 0});
    EXPECT_EQ(ctx.r[3], 0u);
    uint8_t type = 0;
    EXPECT_EQ(system->nand().type(to, &type), Nand::kOk);
    EXPECT_EQ(system->nand().type(from, &type), Nand::kNoExists);
    // A path that fills the whole 64-byte field has no terminator and is rejected.
    fill(mem, kRequest, 128, 'x');
    call("IOS_Ioctl", {fd, 7, kRequest, 64, 0, 0});
    EXPECT_NE(static_cast<int32_t>(ctx.r[3]), 0);
}

TEST_F(HleSystem, IosFsRejectsNullAndShortInputBuffers) {
    constexpr uint32_t kFs = 0x80100000, kRequest = 0x80100100;
    const std::string fs_path("/dev/fs\0", 8);
    mem.copy_in(kFs, bytes(fs_path));
    // Physical 0x00000006 aliases this: a path a null `in` + 6 would read if not rejected.
    const std::string low_path("/tmp/low.dat\0", 13);
    mem.copy_in(0x80000006, bytes(low_path));
    auto system = make_system();
    call("IOS_Open", {kFs, 0});
    const uint32_t fd = ctx.r[3];
    call("IOS_Ioctl", {fd, 9, 0, 0x4A, 0, 0});  // CreateFile
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -4);
    call("IOS_Ioctl", {fd, 3, 0, 0x4A, 0, 0});  // CreateDir
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -4);
    call("IOS_Ioctl", {fd, 8, 0, 128, 0, 0});  // Rename
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -4);
    call("IOS_Ioctl", {fd, 8, 0xFFFFFFC0, 128, 0, 0});  // Rename, second path wraps to 0
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -4);
    uint8_t type = 0;
    EXPECT_EQ(system->nand().type("/tmp/low.dat", &type), Nand::kNoExists);

    // A valid buffer whose declared length does not cover the path field.
    fill(mem, kRequest, 0x4A, 0);
    mem.copy_in(kRequest + 6, bytes(low_path));
    call("IOS_Ioctl", {fd, 9, kRequest, 6, 0, 0});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -4);
    call("IOS_Ioctl", {fd, 9, kRequest, 0x4A, 0, 0});
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(system->nand().type("/tmp/low.dat", &type), Nand::kOk);
}

TEST_F(HleSystem, ViConfigureChangesTheRetraceRate) {
    constexpr uint32_t kRenderMode = 0x80100000;
    Kernel kernel(mem, {0x80F00000, 0x80F00100, 0});
    auto system = make_system();
    call("VIInit", {});
    EXPECT_EQ(system->vi().interval, kTicksPerSecond * 1001 / 60000);  // NTSC until configured
    mem.write32(kRenderMode, 1u << 2);  // PAL
    call("VIConfigure", {kRenderMode});
    EXPECT_EQ(system->vi().interval, kTicksPerSecond / 50);
    system->vi().stop_after = 2;
    kernel.run();
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
    EXPECT_EQ(system->vi().retraces, 2u);
    EXPECT_EQ(kernel.now(), 2 * (kTicksPerSecond / 50));  // no stray 60 Hz retrace
}

TEST_F(HleSystem, TheAiPlaysTheBlockAiInitDmaQueuedFromMemory) {
    constexpr uint32_t kBlock = 0x80123460, kBlockBytes = 384;
    mem.map_hardware_scratch();
    Kernel kernel(mem, {0x80F00000, 0x80F00100, 0});
    auto system = make_system();
    for (uint32_t i = 0; i < kBlockBytes / 2; ++i) mem.write16(kBlock + 2 * i, 7 * i - 600);
    std::vector<int16_t> played;
    system->audio().sink = [&](std::span<const int16_t> stereo) {
        played.assign(stereo.begin(), stereo.end());
        kernel.stop("played a frame", false);
    };
    // A physical address plays the same block; the registers read back what was queued.
    call("AIInitDMA", {kBlock & 0x1FFFFFFF, kBlockBytes});
    EXPECT_EQ(mem.read16(0xCC005030), 0x0012);
    EXPECT_EQ(mem.read16(0xCC005032), 0x3460);
    EXPECT_EQ(mem.read16(0xCC005036), kBlockBytes / 32);
    call("AIStartDMA", {});
    kernel.run();
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();
    ASSERT_EQ(played.size(), kBlockBytes / 2);
    for (uint32_t i = 0; i < played.size(); ++i) EXPECT_EQ(played[i], static_cast<int16_t>(7 * i - 600)) << i;
    EXPECT_EQ(system->audio().stats.peak, 7 * 191 - 600);
}

TEST_F(HleSystem, AiDmaRegistersKeepTheEnableBitAndHardwareLength) {
    mem.map_hardware_scratch();
    Kernel kernel(mem, {0x80F00000, 0x80F00100, 0});
    auto system = make_system();
    call("AIInitDMA", {0x00123460, 384});
    EXPECT_EQ(mem.read16(0xCC005036), 384 / 32);  // not enabled yet
    call("AIStartDMA", {});
    EXPECT_EQ(mem.read16(0xCC005036), 0x8000 | 384 / 32);
    // A later block keeps the AI enabled; the length drops to whole 32-byte units in 15 bits.
    call("AIInitDMA", {0x00123460, 0x100000 + 100});
    EXPECT_EQ(mem.read16(0xCC005036), 0x8000 | 100 / 32);
    EXPECT_EQ(system->audio().dma_length, 96u);
    call("AIInitDMA", {0x00123460, 31});
    EXPECT_EQ(mem.read16(0xCC005036), 0x8000);
    EXPECT_EQ(system->audio().dma_length, 0u);
}

namespace {

// Stand-ins for the AX library functions the DSP model calls: one voice in kAxPbs,
// no aux callbacks.
constexpr uint32_t kAxPbs = 0x80140000;
void ax_get_pbs(PpcContext& ctx, Memory&) { ctx.r[3] = kAxPbs; }
void ax_get_max_voices(PpcContext& ctx, Memory&) { ctx.r[3] = 1; }
void ax_get_no_aux_buffer(PpcContext& ctx, Memory& mem) { mem.write32(ctx.r[3], 0); }
void ax_get_unity_volume(PpcContext& ctx, Memory&) { ctx.r[3] = 0x8000; }

constexpr FunctionEntry kAxFunctions[] = {
    {0x80300000, &ax_get_pbs},
    {0x80300010, &ax_get_max_voices},
    {0x80300020, &ax_get_no_aux_buffer},
    {0x80300030, &ax_get_unity_volume},
};
constexpr GuestSymbol kAxSymbols[] = {
    {0x80300000, "__AXGetPBs"},          {0x80300010, "AXGetMaxVoices"},
    {0x80300020, "__AXGetAuxAInput"},    {0x80300020, "__AXGetAuxAOutput"},
    {0x80300020, "__AXGetAuxBInput"},    {0x80300020, "__AXGetAuxBOutput"},
    {0x80300020, "__AXGetAuxCInput"},    {0x80300020, "__AXGetAuxCOutput"},
    {0x80300030, "AXGetAuxAReturnVolume"}, {0x80300030, "AXGetAuxBReturnVolume"},
    {0x80300030, "AXGetAuxCReturnVolume"},
};

}  // namespace

TEST_F(HleSystem, TheDspMixReachesTheSinkThroughGuestMemory) {
    constexpr uint32_t kTask = 0x80100000, kCommandList = 0x80120000, kMixBuffer = 0x80123460;
    constexpr uint32_t kSamples = 0x00200000;  // physical, as AX addresses voice data
    struct RestoreFunctions {
        std::span<const FunctionEntry> saved = function_table();
        ~RestoreFunctions() { set_function_table(saved); }
    } restore_functions;
    set_function_table(kAxFunctions);
    layout.symbols = kAxSymbols;
    mem.map_hardware_scratch();
    Kernel kernel(mem, {0x80F00000, 0x80F00100, 0});
    auto system = make_system();

    // A running PCM16 voice at full volume on both sides, no resampling.
    for (uint32_t i = 0; i < kAxFrameSamples; ++i) mem.write16(kSamples + 2 * i, 100 * i - 3000);
    mem.write16(kAxPbs + axpb::kState, 1);
    mem.write16(kAxPbs + axpb::kSrcSelect, 2);
    mem.write16(kAxPbs + axpb::kFormat, axpb::kFormatPcm16);
    mem.write32(kAxPbs + axpb::kCurrentAddress, kSamples / 2);
    mem.write32(kAxPbs + axpb::kEndAddress, kSamples / 2 + 1000);
    mem.write32(kAxPbs + axpb::kRatio, 0x10000);
    mem.write16(kAxPbs + axpb::kVolume, 0x8000);
    mem.write16(kAxPbs + axpb::kMix + 0, 0x8000);
    mem.write16(kAxPbs + axpb::kMix + 4, 0x8000);
    // The command list ends with the output command naming the mix buffer.
    const uint16_t list[] = {0x000B, 0x8000, 0x8012, 0x3000, 0x8012, 0x3460, 0x000E};
    for (uint32_t i = 0; i < std::size(list); ++i) mem.write16(kCommandList + 2 * i, list[i]);

    std::vector<std::vector<int16_t>> played;
    system->audio().sink = [&](std::span<const int16_t> stereo) {
        played.emplace_back(stereo.begin(), stereo.end());
        if (played.size() == 2) kernel.stop("played two frames", false);
    };
    call("DSPAddTask", {kTask});
    call("DSPSendMailToDSP", {0xBABE0000 | sizeof(list)});
    call("DSPSendMailToDSP", {kCommandList});
    call("AIInitDMA", {kMixBuffer & 0x1FFFFFFF, 4 * kAxFrameSamples});
    call("AIStartDMA", {});
    kernel.run();
    EXPECT_FALSE(kernel.failed()) << kernel.stop_reason();

    // The first frame plays the block before the DSP mixed into it; the second plays the
    // mix, which the DSP stored big endian like the hardware.
    ASSERT_EQ(played.size(), 2u);
    EXPECT_EQ(played[0], std::vector<int16_t>(2 * kAxFrameSamples, 0));
    EXPECT_EQ(mem.read16(kMixBuffer + 2), static_cast<uint16_t>(-3000));
    ASSERT_EQ(played[1].size(), 2 * kAxFrameSamples);
    for (uint32_t i = 0; i < kAxFrameSamples; ++i) {
        EXPECT_EQ(played[1][2 * i], static_cast<int16_t>(100 * i - 3000)) << i;
        EXPECT_EQ(played[1][2 * i + 1], static_cast<int16_t>(100 * i - 3000)) << i;
    }
    EXPECT_EQ(system->audio().stats.mixed_frames, 1u);
}

TEST_F(HleSystem, PadReadReportsTheGameCubeControllerInPortZero) {
    constexpr uint32_t kStatus = 0x80100000;
    options.controllers = ControllerMode::GameCube;
    auto system = make_system();
    system->input().host[0].buttons = button::kA | button::kStart;
    system->input().host[0].stick_x = 1.0f;
    system->input().host[0].trigger_r = 1.0f;
    call("PADRead", {kStatus});
    EXPECT_EQ(ctx.r[3], 0x80000000u);  // port 0 was read
    EXPECT_EQ(mem.read16(kStatus), 0x1100);
    EXPECT_EQ(static_cast<int8_t>(mem.read8(kStatus + 2)), 100);
    EXPECT_EQ(mem.read8(kStatus + 7), 255);
    EXPECT_EQ(mem.read8(kStatus + 10), 0);
    for (uint32_t port = 1; port < 4; ++port) {
        EXPECT_EQ(static_cast<int8_t>(mem.read8(kStatus + 12 * port + 10)), -1) << port;  // no controller
    }
    // Without a GameCube controller every port is empty, and the Wii Remote is probed instead.
    system->input().mode = ControllerMode::WiiRemote;
    call("PADRead", {kStatus});
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(static_cast<int8_t>(mem.read8(kStatus + 10)), -1);
    call("WPADProbe", {0, kStatus + 0x40});
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(mem.read32(kStatus + 0x40), 0u);  // core controller
    call("WPADProbe", {1, kStatus + 0x40});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -1);
}

TEST_F(HleSystem, KpadReadLatchesButtonEdgesOncePerRetrace) {
    constexpr uint32_t kSamples = 0x80100000, kWpad = 0x80100400;
    options.controllers = ControllerMode::WiiRemote;
    auto system = make_system();
    InputState& host = system->input().host[0];
    host.buttons = button::kA;
    system->vi().retraces = 10;
    call("KPADRead", {0, kSamples, 16});
    ASSERT_EQ(ctx.r[3], 1u);
    EXPECT_EQ(mem.read32(kSamples + 0x00), 0x0800u);  // hold
    EXPECT_EQ(mem.read32(kSamples + 0x04), 0x0800u);  // trig
    EXPECT_EQ(mem.read8(kSamples + 0x5D), 0);         // wpad_err
    // Every read within the same retrace sees the same edge.
    call("KPADRead", {0, kSamples, 16});
    EXPECT_EQ(mem.read32(kSamples + 0x04), 0x0800u);
    system->vi().retraces = 11;
    call("KPADRead", {0, kSamples, 16});
    EXPECT_EQ(mem.read32(kSamples + 0x04), 0u);
    host.buttons = button::kUp;  // the remote is held sideways: screen up is its right
    system->vi().retraces = 12;
    call("KPADRead", {0, kSamples, 16});
    EXPECT_EQ(mem.read32(kSamples + 0x00), 0x0002u);
    EXPECT_EQ(mem.read32(kSamples + 0x08), 0x0800u);  // release

    call("WPADRead", {0, kWpad});
    EXPECT_EQ(mem.read16(kWpad), 0x0002);
    EXPECT_EQ(mem.read8(kWpad + 0x29), 0);  // err
    call("KPADRead", {1, kSamples, 16});
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(static_cast<int8_t>(mem.read8(kSamples + 0x5D)), -1);
}

TEST_F(HleSystem, KpadAndWpadTiltTheWiiWheelWithTheStick) {
    constexpr uint32_t kSamples = 0x80100000, kWpad = 0x80100400;
    options.controllers = ControllerMode::Both;
    auto system = make_system();
    InputState& host = system->input().host[0];
    auto expect_tilt = [&](float steer) {
        const Accel acc = wii_wheel_accel(steer);
        call("KPADRead", {0, kSamples, 16});
        ASSERT_EQ(ctx.r[3], 1u);
        EXPECT_EQ(mem.read_f32(kSamples + 0x0C), acc.x) << steer;
        EXPECT_EQ(mem.read_f32(kSamples + 0x10), acc.y) << steer;
        EXPECT_EQ(mem.read_f32(kSamples + 0x14), acc.z) << steer;
        EXPECT_EQ(mem.read_f32(kSamples + 0x18), 1.0f);  // acc_value
        call("WPADRead", {0, kWpad});
        EXPECT_EQ(static_cast<int16_t>(mem.read16(kWpad + 2)), std::lround(acc.x * 104)) << steer;
        EXPECT_EQ(static_cast<int16_t>(mem.read16(kWpad + 4)), std::lround(acc.y * 104)) << steer;
        EXPECT_EQ(static_cast<int16_t>(mem.read16(kWpad + 6)), std::lround(acc.z * 104)) << steer;
    };
    expect_tilt(0.0f);
    EXPECT_EQ(mem.read_f32(kSamples + 0x14), 0.0f);  // centered: no lean
    host.stick_x = 1.0f;
    expect_tilt(1.0f);
    EXPECT_LT(mem.read_f32(kSamples + 0x14), -0.5f);  // right leans toward -z
    host.stick_x = -1.0f;
    expect_tilt(-1.0f);
    host.stick_x = 0.5f;
    expect_tilt(0.5f);

    // A gamepad's d-pad presses the remote's d-pad (tricks) without turning the wheel.
    host = {};
    host.buttons = button::kLeft;
    system->vi().retraces = 1;
    expect_tilt(0.0f);
    EXPECT_EQ(mem.read32(kSamples), 0x0008u);  // hold: the sideways remote's up
}

TEST_F(HleSystem, KpadAndWpadRejectEmptyBuffersAndUnknownChannels) {
    constexpr uint32_t kSamples = 0x80100000;
    options.controllers = ControllerMode::WiiRemote;
    auto system = make_system();
    // A zero-length sample buffer is never written, not even the error sample.
    fill(mem, kSamples, 0x84, 0xAB);
    call("KPADRead", {0, kSamples, 0});
    EXPECT_EQ(ctx.r[3], 0u);
    for (uint32_t i = 0; i < 0x84; ++i) ASSERT_EQ(mem.read8(kSamples + i), 0xAB) << i;
    call("KPADRead", {1, kSamples, 1});  // no remote on channel 1: one error sample
    EXPECT_EQ(static_cast<int8_t>(mem.read8(kSamples + 0x5D)), -1);

    // Channel 4 does not alias channel 0.
    call("WPADSetExtensionCallback", {0, 0x80001234});
    call("WPADSetExtensionCallback", {4, 0x80005678});
    EXPECT_EQ(ctx.r[3], 0u);
    call("WPADSetExtensionCallback", {0, 0});
    EXPECT_EQ(ctx.r[3], 0x80001234u);
    call("WPADSetSamplingCallback", {0xFFFFFFFF, 0x80005678});
    EXPECT_EQ(ctx.r[3], 0u);
    call("WPADSetDataFormat", {0, 7});
    call("WPADGetDataFormat", {4});
    EXPECT_EQ(ctx.r[3], 0u);
    call("WPADGetDataFormat", {0});
    EXPECT_EQ(ctx.r[3], 7u);
    call("WPADControlDpd", {0, 1, 0});
    call("WPADIsDpdEnabled", {4});
    EXPECT_EQ(ctx.r[3], 0u);
    call("WPADIsDpdEnabled", {0});
    EXPECT_EQ(ctx.r[3], 1u);
}

TEST_F(HleSystem, PadReadReportsEachPlayersGameCubeController) {
    constexpr uint32_t kStatus = 0x80100000;
    options.controllers = ControllerMode::GameCube;
    options.players = 3;
    auto system = make_system();
    system->input().host[0].buttons = button::kA;
    system->input().host[1].buttons = button::kB;
    system->input().host[1].stick_y = -1.0f;
    system->input().host[2].buttons = button::kStart;
    system->input().host[2].trigger_l = 1.0f;
    system->input().host[3].buttons = button::kX;  // no fourth player: never reported
    call("PADRead", {kStatus});
    EXPECT_EQ(ctx.r[3], 0xE0000000u);  // ports 0-2 were read
    EXPECT_EQ(mem.read16(kStatus), 0x0100);
    EXPECT_EQ(mem.read16(kStatus + 12), 0x0200);
    EXPECT_EQ(static_cast<int8_t>(mem.read8(kStatus + 12 + 3)), -100);
    EXPECT_EQ(mem.read16(kStatus + 24), 0x1000);
    EXPECT_EQ(mem.read8(kStatus + 24 + 6), 255);
    for (uint32_t port = 0; port < 3; ++port) EXPECT_EQ(mem.read8(kStatus + 12 * port + 10), 0) << port;
    EXPECT_EQ(mem.read16(kStatus + 36), 0);
    EXPECT_EQ(static_cast<int8_t>(mem.read8(kStatus + 36 + 10)), -1);

    // Wii Remotes only: no GameCube port is read, and each player's remote is there.
    system->input().mode = ControllerMode::WiiRemote;
    call("PADRead", {kStatus});
    EXPECT_EQ(ctx.r[3], 0u);
    for (uint32_t chan = 0; chan < 4; ++chan) {
        call("WPADProbe", {chan, kStatus + 0x40});
        EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), chan < 3 ? 0 : -1) << chan;
    }
}

TEST_F(HleSystem, KpadAndWpadReadEachPlayersWiiRemoteSeparately) {
    constexpr uint32_t kSamples = 0x80100000, kWpad = 0x80100400, kInfo = 0x80100800;
    options.controllers = ControllerMode::WiiRemote;
    options.players = 4;
    auto system = make_system();
    InputHle& in = system->input();
    in.host[0].buttons = button::kA;
    in.host[2].buttons = button::kTwo;
    in.host[3].stick_x = 1.0f;
    system->vi().retraces = 5;
    for (uint32_t chan = 0; chan < 4; ++chan) {
        call("KPADRead", {chan, kSamples + 0x100 * chan, 16});
        EXPECT_EQ(ctx.r[3], 1u) << chan;
    }
    EXPECT_EQ(mem.read32(kSamples + 0x000), 0x0800u);  // player 1: A
    EXPECT_EQ(mem.read32(kSamples + 0x100), 0u);       // player 2: nothing held
    EXPECT_EQ(mem.read32(kSamples + 0x200), 0x0100u);  // player 3: 2
    EXPECT_EQ(mem.read32(kSamples + 0x204), 0x0100u);  // ...pressed this retrace
    // Only player 4 turns the wheel.
    EXPECT_EQ(mem.read_f32(kSamples + 0x014), 0.0f);
    EXPECT_EQ(mem.read_f32(kSamples + 0x314), wii_wheel_accel(1.0f).z);

    // Each remote latches its own edges: player 1 lets go while player 3 keeps holding.
    in.host[0].buttons = 0;
    system->vi().retraces = 6;
    call("KPADRead", {0, kSamples, 16});
    EXPECT_EQ(mem.read32(kSamples + 0x08), 0x0800u);  // release
    call("KPADRead", {2, kSamples, 16});
    EXPECT_EQ(mem.read32(kSamples + 0x00), 0x0100u);
    EXPECT_EQ(mem.read32(kSamples + 0x04), 0u);  // held, not newly pressed
    call("WPADRead", {2, kWpad});
    EXPECT_EQ(mem.read16(kWpad), 0x0100);
    EXPECT_EQ(mem.read8(kWpad + 0x29), 0);

    // Data formats are per channel, and each remote lights its own player LED.
    call("WPADSetDataFormat", {3, 7});
    call("KPADRead", {3, kSamples, 16});
    EXPECT_EQ(mem.read8(kSamples + 0x5F), 7);
    call("KPADRead", {1, kSamples, 16});
    EXPECT_EQ(mem.read8(kSamples + 0x5F), 0);
    call("WPADGetInfoAsync", {2, kInfo, 0});
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(mem.read8(kInfo + 0x15), 0x04);
}

TEST_F(HleSystem, WiiRemoteSpeakersStreamOnlyToTheSelectedChannel) {
    constexpr uint32_t packet = 0x80100000;
    options.controllers = ControllerMode::WiiRemote;
    options.players = 2;
    auto system = make_system();
    AudioState& audio = system->audio();
    auto& speaker = audio.speakers[1];
    call("WPADControlSpeaker", {2, 1, 0});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -1);
    call("WPADSendStreamData", {1, packet, 20});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -2);
    call("WPADControlSpeaker", {1, 1, 0});
    call("WPADIsSpeakerEnabled", {1});
    EXPECT_EQ(ctx.r[3], 1u);
    call("WPADGetInfoAsync", {1, packet + 32, 0});
    EXPECT_EQ(mem.read32(packet + 36), 1u);
    call("WPADControlSpeaker", {1, 4, 0});
    call("WPADCanSendStreamData", {1});
    EXPECT_EQ(ctx.r[3], 1u);
    call("WPADSendStreamData", {1, packet, 21});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -4);
    call("WPADSendStreamData", {1, 0, 20});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -4);
    call("WPADSetSpeakerVolume", {255});
    call("WPADGetSpeakerVolume", {});
    EXPECT_EQ(ctx.r[3], 127u);
    mem.write8(packet, 0x18);
    call("WPADSendStreamData", {1, packet, 20});
    EXPECT_EQ(ctx.r[3], 0u);
    ASSERT_EQ(speaker.queue.size(), 40u);
    EXPECT_EQ(speaker.queue[0], 46);
    EXPECT_EQ(speaker.queue[1], 31);
    EXPECT_TRUE(audio.speakers[0].queue.empty());
    int16_t stereo[2 * kAxFrameSamples] = {};
    call("WPADControlSpeaker", {1, 2, 0});
    mix_remote_speakers(audio.speakers, audio.speaker_volume, stereo);
    EXPECT_EQ(speaker.queue.size(), 22u);
    EXPECT_EQ(stereo[2], 0);
    call("WPADControlSpeaker", {1, 3, 0});
    mix_remote_speakers(audio.speakers, audio.speaker_volume, stereo);
    EXPECT_GT(stereo[2], 0);
    EXPECT_EQ(stereo[2], stereo[3]);
    call("WPADControlSpeaker", {1, 0, 0});
    EXPECT_FALSE(speaker.on);
    EXPECT_TRUE(speaker.queue.empty());
    EXPECT_EQ(speaker.decoder.predictor, 0);
}

TEST_F(HleSystem, PadReadClampsAnalogTriggers) {
    constexpr uint32_t kStatus = 0x80100000;
    options.controllers = ControllerMode::GameCube;
    auto system = make_system();
    system->input().host[0].trigger_l = 2.5f;
    system->input().host[0].trigger_r = -1.0f;
    call("PADRead", {kStatus});
    EXPECT_EQ(mem.read8(kStatus + 6), 255);
    EXPECT_EQ(mem.read8(kStatus + 7), 0);
}

// Stand-ins for the lifted SDK bodies the display-list handlers wrap. GXBeginDisplayList
// points the PI FIFO at the list like GXSetCPUFifo; GXFlush writes the dirty state (one
// BP command) and 32 bytes of padding; GXEndDisplayList flushes through its HLE
// trampoline and then reads the write pointer back, as the real one does.
constexpr uint32_t kPiBase = 0xCC00300C, kPiEnd = 0xCC003010, kPiWrite = 0xCC003014;
constexpr uint32_t kFlushedState = 0x28ABCDEF;

void fake_begin_display_list(PpcContext& ctx, Memory& mem) {
    mem.write32(kPiBase, ctx.r[3] & 0x1FFFFFE0);
    mem.write32(kPiEnd, (ctx.r[3] + ctx.r[4] - 4) & 0x1FFFFFE0);
    mem.write32(kPiWrite, ctx.r[3] & 0x1FFFFFE0);
}

void fake_flush(PpcContext&, Memory& mem) {
    mem.write8(Memory::kGatherPipe, 0x61);
    mem.write32(Memory::kGatherPipe, kFlushedState);
    for (int i = 0; i < 8; ++i) mem.write32(Memory::kGatherPipe, 0);
}

void fake_end_display_list(PpcContext& ctx, Memory& mem) {
    hle_call(1, ctx, mem);  // GXFlush
    const uint32_t write = mem.read32(kPiWrite);
    ctx.r[3] = (write & 0x20000000) ? 0 : write - mem.read32(kPiBase);
}

constexpr HleImport kDisplayListImports[] = {
    {0x80001000, "GXBeginDisplayList", &fake_begin_display_list},
    {0x80001100, "GXFlush", &fake_flush},
    {0x80001200, "GXEndDisplayList", &fake_end_display_list},
};

TEST_F(HleSystem, DisplayListsKeepTheStateFlushedByGXEndDisplayList) {
    constexpr uint32_t kList = 0x80200000;
    mem.map_hardware_scratch();
    auto system = make_system();
    gx::CommandProcessor processor(mem, nullptr);
    system->gx().processor = &processor;
    mem.attach_gather_pipe(&system->gx().fifo);
    register_handlers(gx_handlers());
    ASSERT_EQ(bind(kDisplayListImports).bound, 3u);

    fill(mem, kList, 128, 0xEE);
    call("GXBeginDisplayList", {kList, 64});
    const uint8_t command[] = {0x08, 0x50, 0x00, 0x00, 0x12, 0x34};  // a CP load
    for (const uint8_t byte : command) mem.write8(Memory::kGatherPipe, byte);
    call("GXEndDisplayList", {});
    EXPECT_EQ(ctx.r[3], 64u);  // 6 + 5 + 32 bytes, padded to 32
    for (size_t i = 0; i < sizeof command; ++i) EXPECT_EQ(mem.read8(kList + i), command[i]) << i;
    EXPECT_EQ(mem.read8(kList + 6), 0x61);
    EXPECT_EQ(mem.read32(kList + 7), kFlushedState);
    for (uint32_t i = 11; i < 64; ++i) EXPECT_EQ(mem.read8(kList + i), 0) << i;
    EXPECT_EQ(mem.read8(kList + 64), 0xEE);  // nothing past the list
    EXPECT_TRUE(system->gx().fifo.empty());   // the flush did not leak into the main FIFO
    EXPECT_EQ(mem.gather_pipe(), &system->gx().fifo);

    // Buffers without room (none at all, or less than the list) report overflow and stay untouched.
    for (const uint32_t capacity : {0u, 32u}) {
        fill(mem, kList, 128, 0xEE);
        call("GXBeginDisplayList", {kList, capacity});
        call("GXEndDisplayList", {});
        EXPECT_EQ(ctx.r[3], 0u) << capacity;
        EXPECT_EQ(mem.read8(kList), 0xEE) << capacity;
        EXPECT_TRUE(system->gx().fifo.empty()) << capacity;
        EXPECT_EQ(mem.gather_pipe(), &system->gx().fifo);
    }
}

TEST_F(HleSystem, NandStartsWithTheWiiConnect24SystemFiles) {
    auto system = make_system();
    const fs::path wc24 = options.nand_dir / "shared2/wc24";
    std::ifstream file(wc24 / "nwc24msg.cfg", std::ios::binary);
    std::vector<uint8_t> config((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    ASSERT_EQ(config.size(), 0x400u);
    auto word = [&config](size_t offset) {
        return uint32_t{config[offset]} << 24 | uint32_t{config[offset + 1]} << 16 | uint32_t{config[offset + 2]} << 8 |
               config[offset + 3];
    };
    EXPECT_EQ(word(0), 0x57634366u);  // "WcCf"
    EXPECT_EQ(word(4), 8u);
    uint32_t sum = 0;
    for (size_t offset = 0; offset < 0x3FC; offset += 4) sum += word(offset);
    EXPECT_EQ(word(0x3FC), sum);
    for (const char* name : {"nwc24msg.cbk", "nwc24fl.bin", "nwc24fls.bin", "nwc24dl.bin", "mbox/wc24send.ctl",
                             "mbox/wc24send.mbx", "mbox/wc24recv.ctl", "mbox/wc24recv.mbx"}) {
        EXPECT_TRUE(fs::is_regular_file(wc24 / name)) << name;
    }
    EXPECT_EQ(fs::file_size(wc24 / "nwc24dl.bin"), 0x800u + 120 * 0x200);

    // Files the guest has changed are kept by later boots.
    system.reset();
    write_file(wc24 / "nwc24fl.bin", "changed");
    system = make_system();
    EXPECT_EQ(fs::file_size(wc24 / "nwc24fl.bin"), 7u);
}

namespace {

std::vector<uint8_t> read_bytes(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

uint32_t be32_at(const std::vector<uint8_t>& data, size_t offset) {
    return uint32_t{data[offset]} << 24 | uint32_t{data[offset + 1]} << 16 | uint32_t{data[offset + 2]} << 8 |
           data[offset + 3];
}

uint64_t be64_at(const std::vector<uint8_t>& data, size_t offset) {
    return uint64_t{be32_at(data, offset)} << 32 | be32_at(data, offset + 4);
}

bool valid_wc24_checksum(const std::vector<uint8_t>& config) {
    uint32_t sum = 0;
    for (size_t offset = 0; offset < 0x3FC; offset += 4) sum += be32_at(config, offset);
    return config.size() == 0x400 && be32_at(config, 0x3FC) == sum;
}

// A configuration as earlier RedShell versions seeded it: no Wii number (stage 0).
std::vector<uint8_t> stage_zero_config() {
    std::vector<uint8_t> config(0x400, 0);
    const uint8_t header[] = {0x57, 0x63, 0x43, 0x66, 0, 0, 0, 8};
    std::copy(std::begin(header), std::end(header), config.begin());
    const std::string domain = "@wii.com";
    std::copy(domain.begin(), domain.end(), config.begin() + 0x18);
    uint32_t sum = 0;
    for (size_t offset = 0; offset < 0x3FC; offset += 4) sum += be32_at(config, offset);
    for (int i = 0; i < 4; ++i) config[0x3FC + i] = static_cast<uint8_t>(sum >> (24 - 8 * i));
    return config;
}

void write_bytes(const fs::path& path, const std::vector<uint8_t>& data) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(data.data()),
                                                static_cast<std::streamsize>(data.size()));
}

}  // namespace

TEST_F(HleSystem, TheConsoleIdentityIsGeneratedOnceAndKeptAcrossBoots) {
    constexpr uint32_t kSerial = 0x80100000;
    auto system = make_system();
    const ConsoleIdentity first = system->identity();
    EXPECT_FALSE(first.from_setting_txt);
    EXPECT_EQ(first.code, "LEH");
    ASSERT_EQ(first.serial.size(), 9u);
    EXPECT_NE(first.serial[0], '0');
    EXPECT_EQ(first.mac[0], 0x00);
    EXPECT_EQ(first.mac[1], 0x17);
    EXPECT_EQ(first.mac[2], 0xAB);
    EXPECT_NE(first.device_id, 0u);
    EXPECT_TRUE(fs::is_regular_file(options.nand_dir / "redshell_identity.txt"));

    // The IPL's copy of setting.txt in low memory, which SCGetProductCode/SN parse.
    std::vector<uint8_t> setting(kSettingTxtSize);
    ASSERT_TRUE(mem.copy_out(kSettingTxtAddress, setting));
    const auto settings = decode_setting_txt(setting);
    EXPECT_EQ(settings.at("CODE"), "LEH");
    EXPECT_EQ(settings.at("SERNO"), first.serial);
    EXPECT_EQ(settings.at("AREA"), "EUR");
    EXPECT_EQ(settings.at("GAME"), "EU");
    call("SCGetProductSN", {kSerial});
    EXPECT_EQ(ctx.r[3], 1u);
    EXPECT_EQ(mem.read32(kSerial), std::stoul(first.serial));

    const uint64_t wii_number = system->wii_number();
    EXPECT_TRUE(valid_nwc24_user_id(wii_number));
    EXPECT_EQ(mem.read64(0x800031C0), wii_number);  // where NWC24GetMyUserId reads it before the library opens

    system.reset();
    system = make_system();
    EXPECT_EQ(system->identity().serial, first.serial);
    EXPECT_EQ(system->identity().mac, first.mac);
    EXPECT_EQ(system->identity().device_id, first.device_id);
    EXPECT_EQ(system->wii_number(), wii_number);
}

TEST_F(HleSystem, AnImportedSettingTxtProvidesTheProductCodeAndSerial) {
    ConsoleIdentity imported;
    imported.code = "LEF";
    imported.serial = "123456780";
    const auto encrypted = encode_setting_txt(imported);
    write_bytes(options.nand_dir / "title/00000001/00000002/data/setting.txt",
                std::vector<uint8_t>(encrypted.begin(), encrypted.end()));
    auto system = make_system();
    EXPECT_TRUE(system->identity().from_setting_txt);
    EXPECT_EQ(system->identity().code, "LEF");
    EXPECT_EQ(system->identity().serial, "123456780");
    call("SCGetProductSN", {0x80100000});
    EXPECT_EQ(mem.read32(0x80100000), 123456780u);
}

TEST_F(HleSystem, TheWiiConnect24ConfigurationHasARegisteredWiiNumber) {
    constexpr uint32_t kPath = 0x80100000, kOut = 0x80100100;
    auto system = make_system();
    const fs::path wc24 = options.nand_dir / "shared2/wc24";
    const std::vector<uint8_t> config = read_bytes(wc24 / "nwc24msg.cfg");
    ASSERT_TRUE(valid_wc24_checksum(config));
    EXPECT_EQ(be64_at(config, 0x08), system->wii_number());  // NWC24GetMyUserId
    EXPECT_EQ(be32_at(config, 0x14), kNwc24StageRegistered);  // NWC24GetIdCreationStage
    EXPECT_EQ(read_bytes(wc24 / "nwc24msg.cbk"), config);
    EXPECT_LE(system->wii_number(), kNwc24MaxUserId);

    // KD's "generate user ID" request answers with the same number.
    mem.copy_in(kPath, bytes(std::string_view("/dev/net/kd/request\0", 20)));
    call("IOS_Open", {kPath, 0});
    const uint32_t kd = ctx.r[3];
    call("IOS_Ioctl", {kd, 0x0F, 0, 0, kOut, 32});
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(mem.read32(kOut), 0u);
    EXPECT_EQ(uint64_t{mem.read32(kOut + 4)} << 32 | mem.read32(kOut + 8), system->wii_number());
    EXPECT_EQ(mem.read32(kOut + 12), kNwc24StageRegistered);
}

TEST_F(HleSystem, NewWiiNumbersUseTheConsoleArea) {
    for (const auto& [id, area] : {std::pair{"RMCP01", 2}, {"RMCE01", 1}, {"RMCJ01", 0}, {"RMCK01", 7}}) {
        env.game_id = id;
        options.nand_dir = dir.path() / id;
        auto system = make_system();
        call("SCGetProductArea", {});
        EXPECT_EQ(ctx.r[3], static_cast<uint32_t>(area));
        EXPECT_EQ(system->wii_number(), make_nwc24_user_id(system->identity().device_id, 0, 1, area)) << id;
    }
}

TEST_F(HleSystem, OlderNandsGetAWiiNumberAndRegisteredNumbersAreKept) {
    const fs::path wc24 = options.nand_dir / "shared2/wc24";
    write_bytes(wc24 / "nwc24msg.cfg", stage_zero_config());
    write_bytes(wc24 / "nwc24msg.cbk", stage_zero_config());
    auto system = make_system();
    std::vector<uint8_t> config = read_bytes(wc24 / "nwc24msg.cfg");
    ASSERT_TRUE(valid_wc24_checksum(config));
    EXPECT_EQ(be32_at(config, 0x14), kNwc24StageRegistered);
    EXPECT_TRUE(valid_nwc24_user_id(be64_at(config, 0x08)));
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(&config[0x18])), "@wii.com");
    EXPECT_EQ(read_bytes(wc24 / "nwc24msg.cbk"), config);
    system.reset();

    // A NAND imported from a console keeps its own Wii number.
    const auto existing = make_nwc24_user_id(0xCAFE1234, 3, 1, 2);
    ASSERT_TRUE(existing);
    config = stage_zero_config();
    for (int i = 0; i < 8; ++i) config[0x08 + i] = static_cast<uint8_t>(*existing >> (56 - 8 * i));
    config[0x17] = 1;  // generated, not yet registered
    uint32_t sum = 0;
    for (size_t offset = 0; offset < 0x3FC; offset += 4) sum += be32_at(config, offset);
    for (int i = 0; i < 4; ++i) config[0x3FC + i] = static_cast<uint8_t>(sum >> (24 - 8 * i));
    write_bytes(wc24 / "nwc24msg.cfg", config);
    system = make_system();
    EXPECT_EQ(system->wii_number(), *existing);
    config = read_bytes(wc24 / "nwc24msg.cfg");
    EXPECT_EQ(be64_at(config, 0x08), *existing);
    EXPECT_EQ(be32_at(config, 0x14), kNwc24StageRegistered);
    EXPECT_TRUE(valid_wc24_checksum(config));
}

TEST(HleWc24, WiiNumbersCarryTheirCrc) {
    for (const uint32_t device : {0x00000001u, 0x0403AC68u, 0xFFFFFFFFu}) {
        for (uint16_t counter = 0; counter < 4; ++counter) {
            const auto id = make_nwc24_user_id(device, counter, 1, 2);
            ASSERT_TRUE(id);
            EXPECT_LE(*id, kNwc24MaxUserId);
            EXPECT_TRUE(valid_nwc24_user_id(*id)) << std::hex << *id;
            EXPECT_FALSE(valid_nwc24_user_id(*id ^ 1)) << std::hex << *id;
        }
    }
    EXPECT_NE(*make_nwc24_user_id(0x0403AC68, 0, 1, 2), *make_nwc24_user_id(0x0403AC69, 0, 1, 2));
}

TEST_F(HleSystem, IsfsReadDirListsNandDirectories) {
    constexpr uint32_t kFs = 0x80100000, kPath = 0x80100040, kVectors = 0x80100100, kNames = 0x80100200,
                       kCount = 0x80100300;
    mem.copy_in(kFs, bytes(std::string_view("/dev/fs\0", 8)));
    mem.copy_in(kPath, bytes(std::string_view("/shared2/Pulsar\0", 16)));
    auto system = make_system();
    ASSERT_EQ(system->nand().create_dir("/shared2/Pulsar"), Nand::kOk);
    ASSERT_EQ(system->nand().create_dir("/shared2/Pulsar/RetroRewind6"), Nand::kOk);
    ASSERT_EQ(system->nand().create("/shared2/Pulsar/b.bin"), Nand::kOk);
    ASSERT_EQ(system->nand().create("/shared2/Pulsar/a.bin"), Nand::kOk);
    call("IOS_Open", {kFs, 0});
    const uint32_t fd = ctx.r[3];
    auto vector = [&](uint32_t i, uint32_t base, uint32_t length) {
        mem.write32(kVectors + 8 * i, base);
        mem.write32(kVectors + 8 * i + 4, length);
    };

    // Two vectors: (path) -> (count).
    vector(0, kPath, 64);
    vector(1, kCount, 4);
    call("IOS_Ioctlv", {fd, 4, 1, 1, kVectors});
    ASSERT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(mem.read32(kCount), 3u);

    // Four vectors: (path, max) -> (names, count), with the count word shared by the
    // input limit and the output count as ISFS_ReadDir passes it.
    mem.write32(kCount, 2);
    vector(1, kCount, 4);
    vector(2, kNames, 64);
    vector(3, kCount, 4);
    call("IOS_Ioctlv", {fd, 4, 2, 2, kVectors});
    ASSERT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(mem.read32(kCount), 2u);
    EXPECT_EQ(read_string(mem, kNames), "RetroRewind6");
    EXPECT_EQ(read_string(mem, kNames + 13), "a.bin");
    EXPECT_EQ(mem.read8(kNames + 19), 0u);  // nothing after the second name

    mem.copy_in(kPath, bytes(std::string_view("/shared2/Missing\0", 17)));
    vector(1, kCount, 4);
    call("IOS_Ioctlv", {fd, 4, 1, 1, kVectors});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -106);

    // Malformed requests are rejected before any output vector is cleared.
    mem.copy_in(kPath, bytes(std::string_view("/shared2/Pulsar\0", 16)));
    const auto rejected = [&](uint32_t inputs, uint32_t outputs) {
        mem.write32(kCount, 0xAAAAAAAA);
        call("IOS_Ioctlv", {fd, 4, inputs, outputs, kVectors});
        return static_cast<int32_t>(ctx.r[3]) == -4 && mem.read32(kCount) == 0xAAAAAAAAu;
    };
    vector(0, kPath, 64);
    vector(1, kCount, 4);
    vector(2, kNames, 64);
    vector(3, kCount, 4);
    EXPECT_TRUE(rejected(1, 2));
    EXPECT_TRUE(rejected(2, 1));
    EXPECT_TRUE(rejected(3, 1));
    EXPECT_TRUE(rejected(0, 1));
    // The path must end within its vector: 15 bytes stop short of the terminator.
    vector(0, kPath, 15);
    vector(1, kCount, 4);
    EXPECT_TRUE(rejected(1, 1));
    vector(0, kPath, 16);
    call("IOS_Ioctlv", {fd, 4, 1, 1, kVectors});
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(mem.read32(kCount), 3u);
    // The max_entries vector must hold a readable word.
    vector(1, kCount, 2);
    vector(3, kCount, 4);
    EXPECT_TRUE(rejected(2, 2));
    vector(1, 0, 4);
    EXPECT_TRUE(rejected(2, 2));
}

TEST_F(HleSystem, DolphinDeviceAnswersAndUsbHidIsAbsent) {
    constexpr uint32_t kDolphin = 0x80100000, kHid = 0x80100020, kFile = 0x80100040, kVectors = 0x80100100,
                       kOut = 0x80100200;
    mem.copy_in(kDolphin, bytes(std::string_view("/dev/dolphin\0", 13)));
    mem.copy_in(kHid, bytes(std::string_view("/dev/usb/hid\0", 13)));
    mem.copy_in(kFile, bytes(std::string_view("file\0", 5)));
    auto system = make_system();
    call("IOS_Open", {kHid, 0});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -106);
    call("IOS_Open", {kFile, 1});
    EXPECT_EQ(static_cast<int32_t>(ctx.r[3]), -106);
    call("IOS_Open", {kDolphin, 0});
    const auto fd = static_cast<int32_t>(ctx.r[3]);
    ASSERT_GT(fd, 0);

    mem.write32(kVectors, kOut);
    mem.write32(kVectors + 4, 16);
    call("IOS_Ioctlv", {static_cast<uint32_t>(fd), 0x02, 0, 1, kVectors});  // GET_VERSION
    ASSERT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(read_string(mem, kOut), "RedShell");
    call("IOS_Ioctlv", {static_cast<uint32_t>(fd), 0x01, 0, 1, kVectors});  // GET_ELAPSED_TIME
    ASSERT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(mem.read32(kOut), 0u);                                        // no kernel clock running
    call("IOS_Ioctlv", {static_cast<uint32_t>(fd), 0x0A, 0, 1, kVectors});  // GET_SYSTEM_TIME
    ASSERT_EQ(ctx.r[3], 0u);
    EXPECT_GT(mem.read64(kOut), uint64_t{1'600'000'000'000});  // after 2020
    for (uint32_t discord = 0x07; discord <= 0x09; ++discord) {
        call("IOS_Ioctlv", {static_cast<uint32_t>(fd), discord, 0, 0, kVectors});
        EXPECT_EQ(ctx.r[3], 0u);
    }
}

TEST_F(HleSystem, IosOpenSecondInstructionPopsTheCallersFrame) {
    constexpr uint32_t kPath = 0x80100000;
    mem.copy_in(kPath, bytes(std::string_view("/dev/es\0", 8)));
    auto system = make_system();
    ctx.r[1] = 0x80F00000 - 0x20;  // IO::OpenFix ran IOS_Open's `stwu r1, -0x20(r1)`
    call("IOS_Open_2ndInst", {kPath, 0});
    EXPECT_EQ(ctx.r[3], 3u);
    EXPECT_EQ(ctx.r[1], 0x80F00000u);
}

TEST_F(HleSystem, KamekInitPlacesTheModuleAndRunsItsConstructors) {
    static constexpr GuestPatch kBootPatches[] = {{0x80001614, 0xDEADBEEF, 4}, {0x80001200, 0x01, 1}};
    static constexpr GuestKamek kKamek{"Code.pul.bin", 0x81600000, 0x10,       0x20,       0x81600008,
                                       0x81600010,     0x80242698, 0x80100000, 0x800017B0, {0x50, 0x61, 0x37}};
    // The heap pointer at 0x80100000 -> heap 0x80100010 -> vtable 0x80100020, alloc at +0x14.
    mem.write32(0x80100000, 0x80100010);
    mem.write32(0x80100010, 0x80100020);
    mem.write32(0x80100034, 0x81600100);
    layout.boot_patches = kBootPatches;
    layout.kamek = &kKamek;
    LoadedImage image;
    // Code: a constructor `addi r20, r20, 1; blr`, then the table {ctor, null}.
    image.kamek_image = {0x3A, 0x94, 0x00, 0x01, 0x4E, 0x80, 0x00, 0x20, 0x81, 0x60, 0x00, 0x00, 0, 0, 0, 0};
    static constexpr FunctionEntry kFunctions[] = {
        {0x81600000,
         [](PpcContext& c, Memory&) {
             c.r[20] += 1;
             c.r[3] = 99;
         }},
        // alloc(heap, size, align): records its arguments and returns the linked base.
        {0x81600100, [](PpcContext& c, Memory&) {
             c.r[21] = c.r[3] ^ c.r[4] ^ c.r[5];
             c.r[3] = 0x81600000;
         }}};
    set_function_table(kFunctions);
    fill(mem, 0x81600010, 0x20, 0xAA);
    auto system = std::make_unique<System>(mem, layout, std::move(image), env, options);
    call("__RedShellKamekInit", {0x1234});
    EXPECT_EQ(ctx.r[20], 1u);
    EXPECT_EQ(ctx.r[21], 0x80100010u ^ 0x30u ^ 32u);  // allocated code + BSS, 32-byte aligned
    EXPECT_EQ(ctx.r[3], 0x1234u);                     // the caller sees initMemory's registers
    EXPECT_EQ(mem.read32(0x81600008), 0x81600000u);
    EXPECT_EQ(mem.read32(0x81600010), 0u);  // BSS cleared
    EXPECT_EQ(mem.read32(0x8160002C), 0u);
    EXPECT_EQ(mem.read32(0x80001614), 0xDEADBEEFu);
    EXPECT_EQ(mem.read8(0x80001200), 1u);
    EXPECT_EQ(mem.read32(0x800017B0), 0x50613700u);
    // The hook replaces a `blr`; later calls do nothing.
    call("__RedShellKamekInit", {});
    EXPECT_EQ(ctx.r[20], 1u);
    set_function_table({});
}

TEST_F(HleSystem, KamekInitFaultsWhenTheHeapAllocatesElsewhere) {
    static constexpr GuestKamek kKamek{"Code.pul.bin", 0x81600000, 0x10,       0,          0x81600010,
                                       0x81600010,     0x80242698, 0x80100000, 0x800017B0, {}};
    mem.write32(0x80100000, 0x80100010);
    mem.write32(0x80100010, 0x80100020);
    mem.write32(0x80100034, 0x81600100);
    layout.kamek = &kKamek;
    LoadedImage image;
    image.kamek_image.resize(0x10);
    static constexpr FunctionEntry kFunctions[] = {{0x81600100, [](PpcContext& c, Memory&) { c.r[3] = 0x80500000; }}};
    set_function_table(kFunctions);
    auto system = std::make_unique<System>(mem, layout, std::move(image), env, options);
    EXPECT_THROW(call("__RedShellKamekInit", {}), GuestFault);
    set_function_table({});
}

TEST_F(HleSystem, KamekInitRejectsTablesOutsideRam) {
    // A SHA-1 record at null, a reversed constructor table, and one outside RAM.
    static constexpr GuestKamek kBadSha1{"k.bin", 0x81600000, 0x10, 0, 0x81600008, 0x81600010, 0, 0, 0, {}};
    static constexpr GuestKamek kReversed{"k.bin", 0x81600000, 0x10, 0, 0x81600010, 0x81600008, 0, 0, 0x800017B0, {}};
    static constexpr GuestKamek kUnmapped{"k.bin", 0x81600000, 0x10, 0, 0x70000000, 0x70000008, 0, 0, 0x800017B0, {}};
    for (const GuestKamek* kamek : {&kBadSha1, &kReversed, &kUnmapped}) {
        layout.kamek = kamek;
        LoadedImage image;
        image.kamek_image.resize(0x10, 0xCC);
        auto system = std::make_unique<System>(mem, layout, std::move(image), env, options);
        EXPECT_THROW(call("__RedShellKamekInit", {}), GuestFault) << kamek->ctor_start;
        EXPECT_NE(mem.read32(0x81600000), 0xCCCCCCCCu);  // nothing was placed
    }
}

// A downloaded WWFC payload: header, salt and info, then a body. Returns its body SHA-256.
std::array<uint8_t, 32> write_wwfc_payload(Memory& mem, uint32_t at, uint32_t size, uint32_t version) {
    const char magic[] = "WWFC/Payload";
    for (uint32_t i = 0; i < 12; ++i) mem.write8(at + i, static_cast<uint8_t>(magic[i]));
    mem.write32(at + 0x0C, size);
    for (uint32_t i = 0x10; i < size; i += 4) mem.write32(at + i, 0x01010101u * (i & 0xFF));
    mem.write32(at + 0x144, version);
    std::array<uint8_t, 32> digest{};
    unsigned int length = 0;
    EVP_Digest(mem.host(at + 0x130), size - 0x130, digest.data(), &length, EVP_sha256(), nullptr);
    return digest;
}

TEST_F(HleSystem, WwfcHandoffRunsTheLiftedPayloadOnlyForTheLiftedDownload) {
    constexpr uint32_t kBuffer = 0x80417820, kBase = 0x81680000, kSize = 0x200, kEntry = 0x1A4, kStatic = 0x1B0;
    const std::array<uint8_t, 32> digest = write_wwfc_payload(mem, kBuffer, kSize, 0x1001);
    GuestWwfc wwfc{"p.bin", kBase, kSize, kEntry, kStatic, 0x1001, {}, {}};
    std::copy(digest.begin(), digest.end(), wwfc.body_sha256);
    layout.wwfc = &wwfc;
    // The lifted payload: its header keeps the relocated end pointer.
    mem.write32(kBase, 0x57574643);
    mem.write32(kBase + 0x0C, kBase + kSize);
    // StaticEntry(payload): records its argument and returns WL_ERROR_PAYLOAD_OK.
    static constexpr FunctionEntry kFunctions[] = {{0x81680000 + 0x1B0, [](PpcContext& c, Memory&) {
                                                       c.r[20] = c.r[3];
                                                       c.r[3] = 0;
                                                   }}};
    set_function_table(kFunctions);
    auto system = make_system();

    // A call elsewhere is not a payload handoff.
    ctx.r[3] = kBuffer;
    EXPECT_THROW(dispatch(ctx, mem, kBuffer + 4), GuestFault);
    // HandleResponse: `mtctr buffer + entry_point; bctrl` with r3 = buffer.
    ctx.r[20] = 0;
    dispatch(ctx, mem, kBuffer + kEntry);
    EXPECT_EQ(ctx.r[20], kBase);
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(mem.read32(kBase + 0x10), mem.read32(kBuffer + 0x10));    // the server's signature
    EXPECT_EQ(mem.read32(kBase + 0x12C), mem.read32(kBuffer + 0x12C));  // and salt
    EXPECT_EQ(mem.read32(kBase + 0x0C), kBase + kSize);
    ASSERT_FALSE(system->milestones().empty());
    EXPECT_EQ(system->milestones().back().name, "Retro WFC payload verified and activated (v0.1.1)");

    // A tampered body, and a newer payload of another size, are rejected without running it.
    ctx.r[20] = 0;
    mem.write8(kBuffer + 0x1F0, 0xEE);
    ctx.r[3] = kBuffer;
    EXPECT_THROW(dispatch(ctx, mem, kBuffer + kEntry), GuestFault);
    write_wwfc_payload(mem, kBuffer, kSize + 0x20, 0x1002);
    ctx.r[3] = kBuffer;
    try {
        dispatch(ctx, mem, kBuffer + kEntry);
        ADD_FAILURE() << "a different payload was accepted";
    } catch (const GuestFault& fault) {
        EXPECT_NE(std::string(fault.what()).find("does not match the lifted payload"), std::string::npos);
    }
    EXPECT_EQ(ctx.r[20], 0u);

    // Without a System the fallback is gone.
    system.reset();
    ctx.r[3] = kBuffer;
    write_wwfc_payload(mem, kBuffer, kSize, 0x1001);
    EXPECT_THROW(dispatch(ctx, mem, kBuffer + kEntry), GuestFault);
    set_function_table({});
}

TEST(HleImports, ListMatchesTheRegisteredHandlers) {
    std::set<std::string> listed;
    std::ifstream file(REDSHELL_HLE_IMPORTS);
    ASSERT_TRUE(file) << REDSHELL_HLE_IMPORTS;
    for (std::string line; std::getline(file, line);) {
        line = line.substr(0, line.find('#'));
        const size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos) continue;
        line = line.substr(start, line.find_last_not_of(" \t") + 1 - start);
        if (line.rfind("0x", 0) == 0) line = line.substr(line.find_first_of(" \t") + 1);
        EXPECT_TRUE(listed.insert(line).second) << "listed twice: " << line;
    }
    std::set<std::string> registered;
    for (auto table : {os_thread_handlers(), os_system_handlers(), dvd_handlers(), nand_handlers(), ios_handlers(),
                       vi_handlers(), gx_handlers(), audio_handlers(), input_handlers()}) {
        for (const HandlerEntry& entry : table) EXPECT_TRUE(registered.insert(entry.name).second) << entry.name;
    }
    EXPECT_EQ(listed, registered);
}

}  // namespace
