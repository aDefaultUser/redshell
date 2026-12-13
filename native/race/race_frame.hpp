#pragma once

#include <array>
#include <functional>

#include "course_camera.hpp"
#include "race_grid.hpp"
#include "race_items.hpp"
#include "race_scene.hpp"
#include "suspension.hpp"

namespace native::race {

struct RacerPose {
    rider::GridEntry entry;
    course::DriverState state;
    course::Transform3 pose{};
    std::array<course::Position3, 4> wheels{};
    std::array<float, 4> tireRadii{};
    bool accelerate{}, racing{}, wheel{}, brake{}, drift{};
    float progress{}, steering{};  // One-based course completion and visual steering.
    unsigned place{};
    bool grounded{};
    // The kart moved to its respawn marker on this tick. Subframes do not blend across it.
    bool relocated{};
    unsigned finishMs{}, lap{1};

    bool aheadOf(const RacerPose& other) const {
        // All finishers have the same progress value. Keep their order
        // once they cross, even after the rest of the field finishes.
        if (finishMs != other.finishMs)
            return finishMs && (!other.finishMs || finishMs < other.finishMs);
        if (progress != other.progress) return progress > other.progress;
        return entry.gridSlot < other.entry.gridSlot;
    }
};

struct RaceFrame {
    Status status;
    course::View view{};
    std::array<RacerPose, 12> racers{};  // Player first, then CPU drivers or a Time Trial ghost.
    unsigned racerCount{12};             // Racers in use from the front of racers.
    ItemFrame items;
    // Tilting bridges as their collision stood on this update, in course route order.
    std::array<course::BridgePose, 8> bridges{};
    unsigned bridgeCount{};
    // The object clock of this update and, in a subframe, of the next one. Moving platforms are
    // drawn between the two by the fraction.
    course::ObjectClock objectClock{}, nextObjectClock{};
    unsigned shot{}, fadeAlpha{};
    float animationTick{}, fraction{};
};

// All drawing callbacks target the current 608x456 framebuffer. Update
// animations once for each displayed tick, including ticks with no render.
// Audio follows the simulation two ticks ahead of the displayed frame.
struct Layers {
    using Draw = std::function<void(const RaceFrame&)>;
    Draw objects, racers, postProcess, hud, audio, update;
    using Controls = std::function<course::DriverInput(unsigned, const course::DriverState&, unsigned)>;
    Controls cpu;
};

}  // namespace native::race
