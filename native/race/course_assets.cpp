#include "course_assets.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>

#include "prompt/fonts/message.hpp"

namespace native::course {
namespace {
using Path = std::filesystem::path;
using View = std::span<const std::uint8_t>;

// Cup order differs from the course IDs used by the collision and music systems.
constexpr std::array<unsigned, 32> courseOrder{8,  1,  2,  4,  0,  5,  6,  7,  9,  15, 11, 3,  14, 10, 12, 13,
                                               16, 20, 25, 26, 27, 31, 23, 18, 21, 30, 29, 17, 24, 22, 19, 28};
constexpr std::array<std::string_view, 32> stems{
    "castle_course",       "farm_course",       "kinoko_course",  "volcano_course",  "factory_course",
    "shopping_course",     "boardcross_course", "truck_course",   "beginner_course", "senior_course",
    "ridgehighway_course", "treehouse_course",  "koopa_course",   "rainbow_course",  "desert_course",
    "water_course",        "old_peach_gc",      "old_mario_gc",   "old_waluigi_gc",  "old_donkey_gc",
    "old_falls_ds",        "old_desert_ds",     "old_garden_ds",  "old_town_ds",     "old_mario_sfc",
    "old_obake_sfc",       "old_mario_64",      "old_sherbet_64", "old_koopa_64",    "old_donkey_64",
    "old_koopa_gba",       "old_heyho_gba"};

View slice(View data, std::size_t offset, std::size_t size) {
    if (offset > data.size() || size > data.size() - offset) throw std::runtime_error("Truncated course resource");
    return data.subspan(offset, size);
}
unsigned half(View data, std::size_t offset) {
    const auto bytes = slice(data, offset, 2);
    return unsigned(bytes[0]) * 256 + bytes[1];
}
unsigned word(View data, std::size_t offset) { return half(data, offset) * 65536u + half(data, offset + 2); }

std::u16string plainLabel(std::u16string_view label) {
    std::u16string result;
    while (!label.empty()) {
        if (label.front() == 0x1a) {
            // readMessage has validated the length of each embedded control.
            label.remove_prefix(label[1] >> 9);
        } else {
            result.push_back(label.front());
            label.remove_prefix(1);
        }
    }
    return result;
}

std::string trackStem(std::string_view table, unsigned index) {
    if (!table.starts_with("FILE\r\n") && !table.starts_with("FILE\n"))
        throw std::runtime_error("Missing course filename table");
    while (!table.empty()) {
        const auto end = table.find('\n');
        auto line = table.substr(0, end);
        table.remove_prefix(end == table.npos ? table.size() : end + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const auto eq = line.find('=');
        if (eq == line.npos) continue;
        unsigned number{};
        const auto parsed = std::from_chars(line.data(), line.data() + eq, number, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != line.data() + eq || number != index) continue;
        line.remove_prefix(eq + 1);
        auto name = line.substr(0, line.find('|'));
        if (name.empty() || name.size() > 128 ||
            name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != name.npos)
            throw std::runtime_error("Invalid course archive name");
        return std::string(name);
    }
    throw std::runtime_error("Course filename missing from pack");
}

struct Pack {
    View cups;
    View messages;
    std::string_view filenames;
    unsigned cupCount;

    explicit Pack(View data) {
        if (word(data, 0) != 0x50554c53 || word(data, 4) != 3) throw std::runtime_error("Expected PULS v3 course pack");
        auto info = slice(data, word(data, 8), 12);
        auto start = word(data, 12);
        cups = slice(data, start, word(slice(data, start, 12), 8));
        if (word(info, 0) != 0x494e464f || word(info, 4) != 1 || word(cups, 0) != 0x43555053 || word(cups, 4) != 3)
            throw std::runtime_error("Invalid course pack metadata");
        cupCount = half(cups, 12);
        if (!cupCount || cupCount > 1024) throw std::runtime_error("Invalid cup count");
        // Odd cup counts have a padding cup before the variant slot pairs.
        const auto padded = (cupCount + 1) & ~1u;
        const auto extra = word(cups, 24);
        if (28 + 32 * padded > cups.size() || extra > (cups.size() - 28 - 32 * padded) / 2)
            throw std::runtime_error("Truncated course table");
        const auto messageStart = word(data, 16);
        messages = slice(data, messageStart, word(slice(data, messageStart, 12), 8));
        const auto suffix = data.subspan(messageStart + messages.size());
        filenames = std::string_view(reinterpret_cast<const char*>(suffix.data()), suffix.size());
    }

    // Battle packs (ConfigBT.pul) name every arena in the FILE section and keep them in BT/Tracks.
    void select(CourseSelection& selected, unsigned localCup, bool custom, bool battle = false) const {
        if (localCup >= cupCount) throw std::out_of_range("Grand Prix cup outside course pack");
        const unsigned index = localCup * 4 + selected.race;
        selected.custom = custom;
        selected.track = index;
        auto row = slice(cups, 28 + 8 * index, 8);
        selected.variants = 1 + half(row, 2);
        if (selected.variants > 16) throw std::runtime_error("Too many course variants");
        if (selected.variant >= selected.variants) selected.variant = 0;
        if (selected.variant) {
            unsigned offset = selected.variant - 1;
            for (unsigned i = 0; i < index; ++i) offset += half(cups, 28 + 8 * i + 2);
            if (offset >= word(cups, 24)) throw std::runtime_error("Missing course variant slot");
            row = slice(cups, 28 + 32 * ((cupCount + 1) & ~1u) + 2 * offset, 2);
        }
        selected.courseId = row[0];
        selected.musicId = row[1];
        const auto mid = selected.variant ? 0x420000 + 16 * index + selected.variant : 0x20000 + index;
        selected.label = readMessage(messages, mid);
        const auto stem = !battle && !custom && index < 120 && !selected.variant
                              ? std::to_string(index)
                              : trackStem(filenames, index + 0x1000 * selected.variant);
        selected.archive = (battle ? "BT/Tracks/" : custom ? "CT/Tracks/" : "Tracks/") + stem + ".szs";
    }
};

// PAL battle arenas: course IDs in menu order (Wii stages, then retro stages), and archive stems
// by battle slot (course ID - 32).
constexpr std::array<unsigned, 10> battleOrder{33, 32, 34, 35, 36, 37, 38, 39, 40, 41};
constexpr std::array<std::string_view, 10> battleStems{
    "venice_battle", "block_battle",   "casino_battle",  "skate_battle",    "sand_battle",
    "old_CookieLand_gc", "old_House_ds", "old_battle4_sfc", "old_battle3_gba", "old_matenro_64"};

// Pack names may differ in case from the files (ConfigBT.pul names GCNBC for gcnBC.szs).
Path existing(const Path& root, const std::string& relative) {
    const auto exact = root / relative;
    if (std::filesystem::exists(exact)) return exact;
    const auto wanted = exact.filename().string();
    auto lower = [](std::string s) {
        for (auto& c : s) c = c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c;
        return s;
    };
    if (std::filesystem::is_directory(exact.parent_path()))
        for (const auto& entry : std::filesystem::directory_iterator(exact.parent_path()))
            if (lower(entry.path().filename().string()) == lower(wanted)) return entry.path();
    return exact;
}

void validate(const CourseAssets& course) {
    const auto& model = course.model();
    if (word(model, 0) != 0x62726573 || half(model, 4) != 0xfeff || word(model, 8) < 16 ||
        word(model, 8) > model.size())
        throw std::runtime_error("Invalid course model header");
    const auto& kmp = course.kmp();
    if (word(kmp, 0) != 0x524b4d44 || word(kmp, 4) > kmp.size() || half(kmp, 10) > word(kmp, 4) ||
        half(kmp, 10) < 16 + 4 * half(kmp, 8))
        throw std::runtime_error("Invalid course route header");
    const auto& kcl = course.kcl();
    const auto points = word(kcl, 0), normals = word(kcl, 4), triangles = word(kcl, 8), tree = word(kcl, 12);
    if (points < 0x3c || points > normals || normals > triangles || triangles >= tree || tree >= kcl.size())
        throw std::runtime_error("Invalid course collision offsets");
}

void overlay(Archive& common, const Path& archive) {
    for (auto& [name, data] : loadArchive(archive)) common.insert_or_assign(name, std::move(data));
}
}  // namespace

CourseSelection selectGrandPrix(const Path& filesDir, const Path& modDir, unsigned cup, unsigned race,
                                unsigned variant) {
    if (race >= 4) throw std::out_of_range("Grand Prix race outside cup");
    CourseSelection result;
    result.cup = cup;
    result.race = race;
    result.variant = variant;
    if (modDir.empty()) {
        if (cup >= 8) throw std::out_of_range("Grand Prix cup outside disc");
        result.variants = 1;
        result.variant = 0;
        result.courseId = result.musicId = courseOrder[cup * 4 + race];
        result.archive = "Race/Course/" + std::string(stems[result.courseId]) + ".szs";
        const auto ui = loadArchive(filesDir / "Scene/UI/MenuSingle_E.szs");
        result.label = readMessage(ui.at("message/Common.bmg"), 0x2454 + result.courseId);
    } else {
        const auto data = readFile(modDir / "Binaries/ConfigRT.pul");
        const Pack regular(data);
        if (cup < regular.cupCount) {
            regular.select(result, cup, false);
        } else {
            const auto extra = readFile(modDir / "Binaries/ConfigCT.pul");
            Pack(extra).select(result, cup - regular.cupCount, true);
        }
    }
    result.name = plainLabel(result.label);
    return result;
}

CourseAssets loadGrandPrix(const Path& filesDir, const Path& modDir, unsigned cup, unsigned race, unsigned variant) {
    return loadCourse(filesDir, modDir, selectGrandPrix(filesDir, modDir, cup, race, variant));
}

bool ultraMiniTurbos(const Path& modDir) {
    if (modDir.empty()) return false;
    const auto data = readFile(modDir / "Binaries/ConfigRT.pul");
    return data.size() > 0x46 && data[0x46] != 0;
}

unsigned battleArenaCount(const Path&, const Path& modDir) {
    if (modDir.empty()) return unsigned(battleOrder.size());
    return Pack(readFile(modDir / "Binaries/ConfigBT.pul")).cupCount * 4;
}

namespace {

// One arena from the loaded stage list: PAL's menu messages or Retro Rewind's battle pack.
CourseSelection battleArena(const Archive* menu, const Pack* pack, unsigned arena) {
    CourseSelection result;
    result.variants = 1;
    result.track = arena;
    if (!pack) {
        result.cup = arena / 5;
        result.race = arena % 5;
        result.courseId = result.musicId = battleOrder[arena];
        result.archive = "Race/Course/" + std::string(battleStems[result.courseId - 32]) + ".szs";
        result.label = readMessage(menu->at("message/Common.bmg"), 0x24b8 + result.courseId - 32);
    } else {
        result.cup = arena / 4;
        result.race = arena % 4;
        pack->select(result, result.cup, false, true);
    }
    result.name = plainLabel(result.label);
    return result;
}

}  // namespace

std::vector<CourseSelection> battleArenas(const Path& filesDir, const Path& modDir) {
    std::optional<Archive> menu;
    std::optional<Bytes> data;
    std::optional<Pack> pack;
    if (modDir.empty()) {
        menu = loadArchive(filesDir / "Scene/UI/MenuSingle_E.szs");
    } else {
        data = readFile(modDir / "Binaries/ConfigBT.pul");
        pack.emplace(*data);
    }
    const unsigned count = pack ? pack->cupCount * 4 : unsigned(battleOrder.size());
    std::vector<CourseSelection> arenas;
    for (unsigned i = 0; i < count; ++i) arenas.push_back(battleArena(menu ? &*menu : nullptr, pack ? &*pack : nullptr, i));
    return arenas;
}

CourseSelection selectBattle(const Path& filesDir, const Path& modDir, unsigned arena) {
    if (arena >= battleArenaCount(filesDir, modDir)) throw std::out_of_range("Battle arena outside the stage list");
    if (modDir.empty()) {
        const auto menu = loadArchive(filesDir / "Scene/UI/MenuSingle_E.szs");
        return battleArena(&menu, nullptr, arena);
    }
    const auto data = readFile(modDir / "Binaries/ConfigBT.pul");
    const Pack pack(data);
    return battleArena(nullptr, &pack, arena);
}

CourseAssets loadBattle(const Path& filesDir, const Path& modDir, unsigned arena) {
    auto selection = selectBattle(filesDir, modDir, arena);
    if (!modDir.empty()) selection.archive = existing(modDir, selection.archive).lexically_relative(modDir).string();
    return loadCourse(filesDir, modDir, std::move(selection));
}

CourseAssets loadCourse(const Path& filesDir, const Path& modDir, CourseSelection selection) {
    CourseAssets course{std::move(selection), {}, {}};
    course.members = loadArchive((modDir.empty() ? filesDir : modDir) / course.archive);
    validate(course);
    course.common = loadArchive(filesDir / "Race/Common.szs");
    if (modDir.empty()) {
        overlay(course.common, filesDir / "Race/Common_E.szs");
    } else {
        overlay(course.common, modDir / "UI/Common_U.szs");
        overlay(course.common, modDir / "Assets/CommonAssets.szs");
    }
    return course;
}

const Bytes* CourseAssets::find(std::string_view name) const {
    if (name.starts_with('/')) name.remove_prefix(1);
    const std::string key(name);
    auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : int(c); };
    for (auto* archive : {&members, &common}) {
        if (auto found = archive->find(key); found != archive->end()) return &found->second;
        for (const auto& [path, bytes] : *archive)
            if (std::equal(name.begin(), name.end(), path.begin(), path.end(),
                           [&](char a, char b) { return fold(a) == fold(b); }))
                return &bytes;
    }
    return nullptr;
}
}  // namespace native::course
