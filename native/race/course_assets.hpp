#pragma once

#include <filesystem>
#include <string>
#include <string_view>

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

}  // namespace native::course
