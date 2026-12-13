#pragma once

#include <array>
#include <cstdint>

namespace native::course {

using Position3 = std::array<float, 3>;

// Drivable course objects that have no collision file: the game computes their surface
// from a formula. GCN DK Mountain's rope bridge (514, DKturibashiGC) sways about its long
// axis, and Maple Treeway's net (526, ami) carries a wave down its slope. Both use only
// the object position, never its rotation or scale.
struct AnalyticFloors {
    static constexpr std::uint16_t bridgeId = 514, netId = 526;
    struct Placement {
        std::uint16_t id{};
        Position3 position{};
    };
    static bool covers(std::uint16_t id) { return id == bridgeId || id == netId; }

    struct Contact {
        std::uint32_t type{};  // one KCL type bit
        float depth{};
        Position3 normal{}, push{};
        std::uint16_t attribute{};
    };
    // One object's contact for ObjectDrivable::checkSphereFullPush, or a zero type when there is
    // none. The frame is RaceManager+0x20, and the race stage begins when it reaches 240.
    static Contact contact(const Placement&, Position3 center, float radius, std::uint32_t mask, std::int32_t frame);
};

}  // namespace native::course
