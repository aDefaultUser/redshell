#include "timed_objects.hpp"

#include <cmath>
#include <numbers>

#include "kinoko.hpp"

namespace native::course {
namespace {
constexpr float degree = std::numbers::pi_v<float> / 180;  // 0x3C8EFA35, as Obj_construct uses

// A falling piece drops 10 units an update (0x808AB4CC) for 900 updates (0x808D6708).
constexpr std::int32_t fallUpdates = 900;
constexpr float fallRate = 10;
// Course slot 0x21 keeps the default timing pair whatever the class (0x80817DE8).
constexpr unsigned defaultTimingCourse = 0x21;
}  // namespace

// ObjVolcanoPiece_construct: the class picks a pair of settings, the intact and shaking times in
// seconds. 100cc reads settings 3 and 4, 50cc 5 and 6, any other class 1 and 2. The level phase
// lasts setting 7 plus one update.
FallingPiece::FallingPiece(Position3 position, Position3 rotationDegrees, Position3 scale,
                           const std::array<std::uint16_t, 8>& settings, RaceSettings race)
    : base(position), size(scale), index(std::int16_t(settings[0])) {
    for (unsigned i = 0; i < 3; ++i) radians[i] = rotationDegrees[i] * degree;
    unsigned first = 1;
    if (race.engineClass == 1) first = 3;
    else if (race.engineClass == 0) first = 5;
    if (race.courseId == defaultTimingCourse) first = 1;
    const auto setting = [&](unsigned i) { return std::int32_t(std::int16_t(settings[i])); };
    marks[0] = setting(first) * 60;
    marks[1] = marks[0] + setting(first + 1) * 60;
    marks[2] = marks[1] + setting(7) + 1;
}

std::string FallingPiece::name() const { return "VolcanoPiece" + std::to_string(index); }

FallingPiece::Phase FallingPiece::phase(std::int32_t raceTimer) const {
    if (raceTimer < marks[0]) return Phase::intact;
    if (raceTimer < marks[1]) return Phase::shaking;
    if (raceTimer < marks[2]) return Phase::level;
    if (raceTimer < marks[2] + fallUpdates) return Phase::falling;
    return Phase::fallen;
}

// 0x808187B4 and 0x80819114: the shake steps +5, +10, +15, +20, -5, -10, -15 and -20 in turn from
// the start of its phase, and the fall lowers the piece 10 units an update.
ObjectPose FallingPiece::pose(std::int32_t raceTimer) const {
    auto at = base;
    switch (phase(raceTimer)) {
        case Phase::shaking: {
            std::int32_t step = (raceTimer - marks[0]) % 8 + 1;
            if (step > 4) step = 4 - step;
            at[1] = base[1] + float(step * 5);
            break;
        }
        case Phase::falling: at[1] = base[1] - fallRate * float(raceTimer - marks[2]); break;
        case Phase::fallen: at[1] = base[1] - fallRate * float(fallUpdates); break;
        default: break;
    }
    return {at, radians, size[1], size};
}

bool FallingPiece::moves(std::int32_t raceTimer) const {
    const auto now = phase(raceTimer);
    return now != Phase::intact && now != Phase::fallen;
}

ObjectPose FallingPiece::collisionPose(std::int32_t raceTimer) const {
    if (phase(raceTimer) == Phase::intact) return placement();
    if (phase(raceTimer) == Phase::fallen) return pose(marks[2] + fallUpdates - 1);
    return pose(raceTimer);
}

// Fallen, the race timer runs with the updates, so the last falling update is as many updates
// back as the timer is past it.
std::uint32_t FallingPiece::collisionRounds(const ObjectClock& clock) const {
    switch (phase(clock.raceTimer)) {
        case Phase::intact: return 0;
        case Phase::fallen: {
            const auto since = std::uint32_t(clock.raceTimer - (marks[2] + fallUpdates - 1));
            return clock.updates > since ? clock.updates - since : 0;
        }
        default: return clock.updates;
    }
}

// Once settled, done stays at the round that settled, so any later count reuses it.
Position3 PieceRotation::after(std::uint32_t rounds) {
    if (rounds < done) {
        current = placement;
        done = 0;
        settled = false;
    }
    while (done < rounds && !settled) {
        const auto next = ObjectFrame::calcRPY(ObjectFrame::makeRT(current, {}));
        settled = next == current;
        current = next;
        ++done;
    }
    return current;
}

// While the piece moves, each update hands its collision the change of height from the update
// before (0x808187B4 with a second pose one update earlier). Before that it has none, and once
// fallen the last fall step stays.
Position3 FallingPiece::movement(std::int32_t raceTimer) const {
    if (phase(raceTimer) == Phase::intact) return {};
    const std::int32_t at = moves(raceTimer) ? raceTimer : marks[2] + fallUpdates - 1;
    return {0, pose(at).position[1] - pose(at - 1).position[1], 0};
}

ObjectPose FallingPiece::between(std::int32_t raceTimer, std::int32_t nextTimer, float fraction) const {
    auto from = pose(raceTimer);
    const auto to = pose(nextTimer);
    // A shake jumps between steps, so only the fall blends.
    if (phase(raceTimer) == Phase::falling || phase(nextTimer) == Phase::falling)
        from.position[1] = std::lerp(from.position[1], to.position[1], fraction);
    return from;
}

}  // namespace native::course
