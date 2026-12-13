#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "object_clock.hpp"

namespace native::course {

using Position3 = std::array<float, 3>;

// Drivable course objects that have no collision file: the game computes their surface
// from a formula. GCN DK Mountain's rope bridge (514, DKturibashiGC) sways about its long
// axis, Maple Treeway's net (526, ami) carries a wave down its slope and Rainbow Road's wave
// road (516, aurora) rises and falls along its length. Scrapheap Trail's quicksand (524) sinks
// toward its center and swells in a wave on a cycle. All use only the object position, never
// its rotation or scale.
struct AnalyticFloors {
    static constexpr std::uint16_t bridgeId = 514, waveId = 516, netId = 526, quicksandId = 524;
    struct Placement {
        std::uint16_t id{};
        Position3 position{};
        std::uint16_t row{0xffff};  // course route object, for its presence
    };
    static bool covers(std::uint16_t id) { return id == bridgeId || id == waveId || id == netId || id == quicksandId; }
    // Objects with a surface but no moving joints to draw.
    static bool posed(std::uint16_t id) { return id != quicksandId; }

    struct Contact {
        std::uint32_t type{};  // KCL type bits. The wave road adds a boost ramp (type 7) entry.
        float depth{};
        Position3 normal{}, push{};
        std::uint16_t attribute{};
        // The movement vector the object offers ColInfo +0x3C at the contact's depth.
        std::optional<Position3> movement{};
    };
    // One object's contact for ObjectDrivable::checkSphereFullPush, or a zero type when there is
    // none. The frame is RaceManager+0x20, and the race stage begins when it reaches 240.
    static Contact contact(const Placement&, Position3 center, float radius, std::uint32_t mask, std::int32_t frame);

    // The joints an object's update moves, in the order it moves them, for drawing only: the
    // bridge's rotation in degrees for joint02 to joint037, the net's translation for joint1
    // to joint24 and the wave's translation for joint3 to joint38.
    static constexpr unsigned maximumJoints = 36;
    struct Pose {
        std::array<Position3, maximumJoints> joints{};
    };
    static unsigned jointCount(std::uint16_t id) { return id == netId ? 24 : maximumJoints; }
    // The pose after the clock's update. Before the race stage the bridge and the net hold
    // frame 0, and the wave reads its own count of earlier updates.
    static Pose pose(std::uint16_t id, const ObjectClock&);
};

}  // namespace native::course
