#pragma once

// Riivolution disc patches: the <file> and <folder> rules of a Riivolution XML's
// selected options, resolved against an SD card directory and merged into the disc's
// FST. (Its <memory> patches are code, which `redshell lift --riivolution` applies.)

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace redshell {

// "Option=Choice"; an empty choice disables the option.
struct RiivolutionChoice {
    std::string option;
    std::string choice;
};
std::optional<RiivolutionChoice> parse_riivolution_choice(std::string_view text);

struct RiivolutionDisc {
    // The disc's FST with every replaced or added file: unreplaced files keep their disc
    // offsets, the others get distinct offsets past the end of the disc.
    std::vector<uint8_t> fst;
    // Disc path ("/Race/Course/castle_course.szs", as spelled in `fst`) -> host file.
    std::vector<std::pair<std::string, std::filesystem::path>> files;
    // Rules skipped or not applied: missing external files or folders, <savegame>, ...
    std::vector<std::string> notes;
    size_t replaced = 0;
    size_t added = 0;
};

// Applies the rules of the selected options (with no `choices`, a `Pack` option is
// enabled, and other options use their `default`) to `fst`. Paths in the XML are
// relative to `sd_root` and matched case-insensitively, like the console's SD driver.
// Throws std::runtime_error for malformed XML or unknown options and choices.
RiivolutionDisc apply_riivolution(const std::filesystem::path& xml, const std::filesystem::path& sd_root,
                                  std::span<const RiivolutionChoice> choices, std::span<const uint8_t> fst);

// The SD root a Riivolution XML's paths are relative to: the parent of its directory
// ("<sd>/riivolution/Mod.xml" -> "<sd>").
std::filesystem::path default_riivolution_root(const std::filesystem::path& xml);

}  // namespace redshell
