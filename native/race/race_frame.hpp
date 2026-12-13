#pragma once

#include <array>
#include <functional>
#include <vector>

#include "course_camera.hpp"
#include "race_grid.hpp"
#include "race_items.hpp"
#include "race_scene.hpp"
#include "suspension.hpp"
#include "traffic.hpp"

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
    // A battle's item table row (1 to 3); races draw by place.
    unsigned itemRow{};
    bool grounded{};
    // The kart moved to its respawn marker on this tick. Subframes do not blend across it.
    bool relocated{};
    // From the relocation until the lowered kart touches the ground. The relocation resets the
    // kart status and the drive direction step stays off, so CPU blocked counts hold.
    bool respawning{};
    // A damage reaction (KartAction, status +8 bit 0) holds the controls on the next update.
    bool damaged{};
    unsigned finishMs{}, lap{1};
    // The lap, checkpoint and completion that Retro course extensions read for this racer.
    course::RaceStanding standing{};

    bool aheadOf(const RacerPose& other) const {
        // All finishers have the same progress value. Keep their order
        // once they cross, even after the rest of the field finishes.
        if (finishMs != other.finishMs)
            return finishMs && (!other.finishMs || finishMs < other.finishMs);
        if (progress != other.progress) return progress > other.progress;
        return entry.gridSlot < other.entry.gridSlot;
    }
};

// One battle entrant as the round's scoring left it on this update.
struct BattleRacer {
    int score{};
    unsigned balloons{}, coins{}, rank{1};
    std::uint8_t team{};  // 0 for none, 1 red, 2 blue
    bool out{};           // without balloons, waiting to be revived
    bool ghost{};         // out, or revived and not yet released
};

struct BattleView {
    Battle game{Battle::none};
    bool teams{};
    std::array<int, 2> teamPoints{};  // red, blue
    std::array<BattleRacer, 12> racers{};
    std::vector<Vec3> coins;  // coins on the field
};

struct RaceFrame {
    Status status;
    course::View view{};
    std::array<RacerPose, 12> racers{};  // Player first, then CPU drivers or a Time Trial ghost.
    unsigned racerCount{12};             // Racers in use from the front of racers.
    ItemFrame items;
    BattleView battle;
    // Tilting bridges as their collision stood on this update, in course route order.
    std::array<course::BridgePose, 8> bridges{};
    unsigned bridgeCount{};
    // Course traffic as this update left it, after its object update and the kart checks, in
    // route order. Subframes blend each vehicle toward its own row in the next update.
    std::vector<TrafficView> traffic;
    // The object clock of this update and, in a subframe, of the next one. Moving platforms are
    // drawn between the two by the fraction.
    course::ObjectClock objectClock{}, nextObjectClock{};
    // Which racers see each conditional course object on this update, from the standings that
    // began it. Subframes keep the earlier tick's presence.
    course::ObjectPresence presence{};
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
