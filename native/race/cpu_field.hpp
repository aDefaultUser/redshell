#pragma once

// Offline CPU opponents for the eleven grid racers after the player, ported from verified
// studies of the CPU route, lanes, branches, start boost, rank manager and speed cap. One
// field owns the shared random stream, the rank manager and the lane ownership of every
// opponent, so opponents advance together in index order.
//
// Relies on course::CpuInput, DriverInput::cpu and RacerPose::lap, with
// RacerPose::progress as the raw one-based race completion.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "course_assets.hpp"
#include "race_frame.hpp"
#include "race_grid.hpp"
#include "race_scene.hpp"
#include "race_timing.hpp"
#include "rank_manager.hpp"
#include "route.hpp"

namespace native::race {

namespace cpu {

// EGG::Vector3f::normalise2 leaves vectors at or below epsilon unchanged.
Vec3 normalise(Vec3);
// Lateral offset change at setup and at each route advance, in whole units from -100 to 99.
float lateralDelta(Random&);
// Lateral offset change from a kart bump, from the impulse along the recipient's forward axis.
float bumpDelta(float forwardImpulse);
// Grid column offset before the random change. startRank is one-based, pole is STGI byte 1.
float startingOffset(unsigned startRank, bool pole, float limit);
// Symmetric clamp in the original comparison order. A NaN offset becomes the limit.
float clampOffset(float offset, float limit);
// One of twelve lanes across the point width, with the hardware's saturating float conversion.
int lane(float offset, float limit);
// The offset unchanged when its lane is free, otherwise the centre of the first free lane.
float freeLane(float offset, float limit, const std::array<bool, 12>& taken);
// Signed horizontal turn at current, zero when previous or next is the current point.
float cornerAngle(Vec3 previous, Vec3 current, Vec3 next);
Vec3 targetPoint(Vec3 current, Vec3 next, float offset, float limit, float corner, float bias);
// Route advance test with the previous tick's route state and this tick's kart position.
bool reached(Vec3 target, Vec3 previous, Vec3 current, Vec3 next, int mode, float radius, Vec3 position);

struct SpeedInputs {
    std::array<float, 3> param{};  // kartAISpdParam row: base offset, gap scale, slow speed
    float weight{}, catchUp{10}, ramp{}, decay{1}, pulse{}, bonus{};
    float scale{1};                // Retro class multiplier times the STGI speed factor
    unsigned rank{1}, slot{1};     // CPU-only rank and the rank manager's slot
    float slotFraction{}, gap{};   // gap to the lead CPU
    bool slow{};
};
float speedTarget(const SpeedInputs&);  // weight * decay + 70 * scale + base (speed controller +0x28)
float speedCap(const SpeedInputs&);
float decayWeight(unsigned engineClass, unsigned cpuMode);

// CheckpointHolder_computeMeanTotalDistance: the mean CKPT midpoint distance of one lap from
// the last key 0 checkpoint, averaged over branches. 0 without a finish line.
float meanLapLength(const CourseRoute&);

}  // namespace cpu

class CpuField {
public:
    static constexpr unsigned count = 11;
    static constexpr unsigned launchTick = port::cup::RaceTiming::raceStart;  // start boost
    static constexpr unsigned firstInputTick = launchTick + 1;                // first CPU input
    // The setup seed of the offline PAL study run (the game derives it from OSGetTick).
    static constexpr std::uint32_t defaultSeed = 0x542d304d;

    struct Route {
        std::uint8_t previous{}, current{}, next{};
        int mode{2};
        float radius{1000}, offset{}, limit{}, corner{};
        Vec3 target{};
        std::array<std::uint8_t, 2> earlier{};  // the two points before previous, newest first
    };
    // Blocked-route correction (0x80744F8C, 0x80745164): count slow updates, then drive slowly
    // back along the route until the kart faces its target again. Switches apply next tick.
    struct Correction {
        bool active{}, request{};
        unsigned slow{}, wall{}, phase{}, timer{};
        float amount{};  // 0 at the target, 1 to 3 back through the previous points
        Vec3 last{};
        // Forced rescue checks (0x80744DAC, 0x80744EE4): positions sampled every 31 counted
        // updates, the run of samples within 200 of the one before, and updates since a point.
        unsigned age{}, shortSamples{}, sincePoint{};
        Vec3 sample{};
    };
    struct Opponent {
        Route route{};
        float ramp{}, decay{1}, speedTarget{}, speedCap{};
        float visual{};    // steering animation before the display clamp
        Correction correction{};
        int startBoost{};  // -1 burnout, 0 none, 1 to 5 the launch boost level
        bool rescue{};     // this update requested a forced rescue (0x807456C0)
    };

    // Runs the setup pass and the rank manager's gridTick 0 update.
    CpuField(const CourseRoute&, const course::CourseAssets&, const Selection&, const rider::Grid&, bool retro,
             std::uint32_t seed = defaultSeed);

    // Once per logical tick from gridTick 411 (RaceTiming::raceStart), before
    // Driver::advanceAll, with the frame of the previous tick. Opponent i drives racer i + 1.
    void advance(const RaceFrame& previous, unsigned gridTick, std::span<course::DriverInput, count> opponents);
    // AIPathHandler::addOffsetRateAndRecalcTargetTrans (0x8073BD08): a kart bump moves the
    // opponent sideways on its path. advance() applies cpu::bumpDelta of the previous frame's bump.
    void addOffset(unsigned index, float amount);
    // Enemy::AI::onOutOfBounds (0x807263B0) when the kart reaches its respawn marker at
    // position: a forced path reset at the marker's enemy point (0x8073BB50 into 0x8073C110),
    // drawing the follower and lateral offset as an advance does, and a cleared blocked-route
    // state (0x80744C24). Call after advance() on the relocation update, in player order.
    void respawn(unsigned index, const Respawn& marker, Vec3 position);

    const Opponent& opponent(unsigned index) const { return field.at(index); }
    const cpu::RankManager& ranks() const { return manager; }
    bool hasRoute() const { return !points.empty(); }
    float lapLength() const { return meanLap; }
    unsigned cpuMode() const { return mode; }
    const std::array<float, 3>& speedParam() const { return param; }
    // The field's share of the race stream. Other ported consumers may draw from it in order.
    cpu::Random& random() { return stream; }

private:
    struct Point {
        Vec3 position;
        float limit;
        bool preferred;
        std::vector<std::uint8_t> successors;
    };

    std::uint8_t follower(std::uint8_t point);
    std::uint8_t chooseBranch(std::uint8_t point);
    Route setupRoute(std::uint8_t start, unsigned startRank);
    void advanceRoute(unsigned index);
    // Updates the correction state and returns its target, or nothing in ordinary driving.
    std::optional<Vec3> correct(unsigned index, const RacerPose&, bool driving, bool reachedPoint);
    // The two checks that run in both states. True when the kart needs a forced rescue.
    bool stuck(Correction&, Vec3 position, bool counting, bool running, bool reachedPoint);

    std::vector<Point> points;
    std::array<Opponent, count> field{};
    std::array<float, 3> param{};
    cpu::Random stream;
    cpu::RankManager manager;
    float meanLap{}, weight{}, bias{}, humanBaseSpeed{}, speedScale{1};
    unsigned mode{}, engine{}, laps{};
    bool pole{}, launched{};
};

}  // namespace native::race
