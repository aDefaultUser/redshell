#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "archive.hpp"

namespace native::course {

struct CourseSelection {
    std::u16string name;   // Plain English track name.
    std::u16string label;  // Original UTF-16 name including formatting.
    std::string archive;   // Relative to the disc files or mod directory.
    unsigned cup{}, race{}, variant{}, variants{};
    unsigned courseId{}, musicId{};
    // Retro Rewind: the track's index within its regular or custom pack, four per cup.
    bool custom{};
    unsigned track{};
};

struct CourseAssets : CourseSelection {
    Archive members;  // Course archive, including map, sky, objects and post effects.
    Archive common;   // Resolved shared models, physics tables, BSP and default lighting.

    const Bytes& model() const { return members.at("course_model.brres"); }
    const Bytes& kmp() const { return members.at("course.kmp"); }
    const Bytes& kcl() const { return members.at("course.kcl"); }

    // Accept archive paths with or without a leading slash. Course files take priority.
    const Bytes* find(std::string_view path) const;
};

// Zero-based Grand Prix indices, four races per cup. An empty mod directory
// selects the PAL disc. Retro Rewind orders its regular cups before custom cups.
CourseSelection selectGrandPrix(const std::filesystem::path& filesDir, const std::filesystem::path& modDir = {},
                                unsigned cup = 0, unsigned race = 0, unsigned variant = 0);
CourseAssets loadGrandPrix(const std::filesystem::path& filesDir, const std::filesystem::path& modDir = {},
                           unsigned cup = 0, unsigned race = 0, unsigned variant = 0);

// Whether Retro Rewind's course pack enables ultra mini-turbos: ConfigRT.pul byte 0x46, in its
// INFO section. False for PAL (an empty mod directory).
bool ultraMiniTurbos(const std::filesystem::path& modDir);

// Battle arenas by zero-based menu index: PAL's ten disc stages (Wii, then retro), or Retro
// Rewind's ConfigBT.pul entries, four per cup, from BT/Tracks. courseId is the battle slot 32 to
// 41 that rules, music and objects use; cup and race give the index within the stage group.
unsigned battleArenaCount(const std::filesystem::path& filesDir, const std::filesystem::path& modDir = {});
// Every arena of the stage list, reading the list once.
std::vector<CourseSelection> battleArenas(const std::filesystem::path& filesDir, const std::filesystem::path& modDir = {});
CourseSelection selectBattle(const std::filesystem::path& filesDir, const std::filesystem::path& modDir,
                             unsigned arena);
CourseAssets loadBattle(const std::filesystem::path& filesDir, const std::filesystem::path& modDir, unsigned arena);

// The archive and shared race files of a selection.
CourseAssets loadCourse(const std::filesystem::path& filesDir, const std::filesystem::path& modDir,
                        CourseSelection selection);

}  // namespace native::course
