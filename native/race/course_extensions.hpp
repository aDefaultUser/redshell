#pragma once

// Retro Rewind course extensions: object conditions (enable.cobj), path group masks
// (enable.rgrp) and indexed object resources. Each marker is a course archive member, which
// may be empty, and each is tested on its own.

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "archive.hpp"

namespace native::race {
struct CourseRoute;
}

namespace native::course {

// What RaceManager::Player holds for one racer, as the extensions read it: the current lap
// (+0x24, zero before the first crossing and lowered again by a reverse crossing), the
// checkpoint (+0x0A) and the one-based race completion (+0x0C).
struct RaceStanding {
    std::uint16_t lap{}, checkpoint{};
    float completion{};
};

// Which racers see each course route object on one update (803CA2EC). Rows without a
// condition, and every row of a course without enable.cobj, are always present. Each race
// frame carries its own copy, so drawing never reads the physics.
class ObjectPresence {
public:
    static constexpr unsigned unscoped = 0xff;      // a query outside any racer's own update
    static constexpr std::uint16_t noRow = 0xffff;  // a placement that is not a route object

    // Collision and pickups. The broad search must keep the row (803CA738 clears its drivable
    // and collision flags otherwise), and a racer's query also needs the racer's own standing to
    // show it (803CAA40, 803CA8AC). Racers past the twelfth slot count as unscoped (803C9AF4).
    bool collides(std::size_t row, unsigned racer = unscoped) const {
        if (row >= rows.size()) return true;
        const auto& state = rows[row];
        return state.broad && (racer >= 12 || (state.seen >> racer & 1));
    }
    // Drawing, which follows the camera racer.
    bool drawn(std::size_t row) const { return row >= rows.size() || rows[row].drawn; }

private:
    friend class ObjectConditions;
    struct Row {
        std::uint16_t seen{0xffff};  // bit r: racer r's own standing shows the row
        bool broad{true}, drawn{true};
    };
    std::vector<Row> rows;  // empty when no row has a condition
};

// The conditions of enable.cobj (803C9C64, 803C9DCC) in GOBJ presence bits 3 to 11 and the
// reference halfword, on top of the usual presence bit for the local player count. Modes 1 and
// 3 test the lap, 2 and 4 the checkpoint sector in eighths of the course, 5 and 6 the race
// progress in hundredths of a lap, and 3, 4 and 6 invert. Endpoints are inclusive and a reversed
// interval wraps. Modes 0 and 7 have no condition.
class ObjectConditions {
public:
    ObjectConditions(const race::CourseRoute&, const Archive& course);
    bool enabled() const { return !conditions.empty(); }

    // Whether a racer in this standing sees a row (803CA124).
    bool shows(std::size_t row, const RaceStanding&) const;
    // One update's presence. viewers is a bit mask of the racers the broad search follows: the
    // local screen's racer in a race, every human and ghost in a Time Trial (803CA268). It keeps
    // a row that any viewer sees, or every row when no viewer exists. Drawing follows the camera
    // racer.
    ObjectPresence presence(std::span<const RaceStanding> racers, unsigned viewers, unsigned camera) const;

private:
    struct Condition {
        std::uint8_t mode{}, low{}, high{};  // presence bits 3 to 5, 6 to 8 and 9 to 11
        std::uint8_t lowPart{}, highPart{};  // progress hundredths added to each endpoint lap
    };
    std::vector<Condition> conditions;  // one per route object, empty without any condition
    unsigned laps{}, checkpoints{};
};

// The path group masks of enable.rgrp (803CAF1C). ENPH and ITPH setting bits 1 to 8 close a
// group to racers on that zero-based lap, and bit 9 instead closes every other lap when any of
// them is set. Bit 0 has no effect here.
class PathGroups {
public:
    enum class Kind { enemy, item };
    PathGroups(const race::CourseRoute&, const Archive& course);
    bool enabled() const { return on; }

    // The zero-based lap a racer's links test (803CB078).
    std::uint8_t lap(const RaceStanding&) const;
    // Of the links from one point into enemy or item points, in their order, those a racer on
    // this lap may take, or all of them when each is closed (803CB460 to 803CB7D0). Callers filter
    // before any random choice, so the draw sees only the open links.
    std::vector<std::uint8_t> open(Kind, std::span<const std::uint8_t> points, std::uint8_t lap) const;

private:
    bool closed(Kind, std::uint8_t point, std::uint8_t lap) const;
    bool on{};
    unsigned laps{};
    // The setting of the last group that lists each point (803CB19C), by kind.
    std::array<std::array<std::uint16_t, 256>, 2> settings{};
};

// The resource stem one route object loads (803D21A4): "stem_N" when the course archive has
// that file with the extension, otherwise the stem. N counts the earlier route rows with the
// same object ID, present or not. A trailing underscore and digits are replaced. Models
// (".brres", 803D2320) and collision (".kcl", 803D2360) resolve independently. Retro only.
std::string indexedResource(const race::CourseRoute&, std::size_t row, std::string_view stem,
                            std::string_view extension, const Archive& course);

}  // namespace native::course
