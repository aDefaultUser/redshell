#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "moving_objects.hpp"

namespace native::course {

// What an object reads from RaceConfig when it is built: the engine class word at +0xB6C (0 for
// 50cc, 1 for 100cc, 2 for 150cc; the live Retro mode) and the course slot at +0xB68.
struct RaceSettings {
    unsigned engineClass{2};
    unsigned courseId{};
};

// 508 VolcanoPiece (ObjVolcanoPiece, 0x80817DE8): a piece of road that stands, shakes, rests and
// then falls, on the race timer (RaceManager+0x20). Its collision files stay in its own frame at
// the KMP Y scale: the intact "VolcanoPiece%d.kcl" of setting 0, and the optional "b" and "c"
// files.
class FallingPiece {
public:
    static constexpr std::uint16_t objectId = 508;
    enum class Phase { intact, shaking, level, falling, fallen };

    FallingPiece(Position3 position, Position3 rotationDegrees, Position3 scale,
                 const std::array<std::uint16_t, 8>& settings, RaceSettings race);

    // "VolcanoPiece%d": the model in the object's resource file and the stem of its collision files.
    std::string name() const;
    // 0x80818FCC on the race timer.
    Phase phase(std::int32_t raceTimer) const;
    // Where the piece stands on this timer (0x808187B4).
    ObjectPose pose(std::int32_t raceTimer) const;
    ObjectPose placement() const { return {base, radians, size[1], size}; }
    // Whether its intact and "b" collision move on this timer: they keep the placement before the
    // shake and the last falling pose once fallen (0x80818334 skips phases 0 and 4).
    bool moves(std::int32_t raceTimer) const;
    // The collision pose on this timer, as 0x80818334 last set it, at the placement rotation.
    ObjectPose collisionPose(std::int32_t raceTimer) const;
    // The rotation rounds (see PieceRotation) behind that collision pose after this update: none
    // while intact, the update's own count while it moves, and that of the last falling update
    // once fallen.
    std::uint32_t collisionRounds(const ObjectClock& clock) const;
    // The movement vector of the intact and "b" files on this timer, as 0x80818334 last set it.
    Position3 movement(std::int32_t raceTimer) const;
    // The pose drawn between two updates.
    ObjectPose between(std::int32_t raceTimer, std::int32_t nextTimer, float fraction) const;

private:
    Position3 base{}, radians{}, size{1, 1, 1};
    std::int16_t index{};
    // The ends of the intact, shaking and level phases. The fall lasts 900 updates after the last.
    std::array<std::int32_t, 3> marks{};
};

// The rotation a falling piece's pose (0x808187B4) builds with. Every object update copies that
// pose into the transform and clears the rotation flag (+0x54, 0x80819400), so the first pose
// after it takes the rotation back from the matrix with calcRPY. The table sine moves the angles
// a little on each round until they settle or cycle, which can take thousands of updates: Retro
// 57/2's yaw 250 settles at 248.9074 after 302. A query in a moving phase runs the update's
// round, so after n updates its collision has had n rounds and the transform drawn n - 1.
class PieceRotation {
public:
    explicit PieceRotation(Position3 radians) : placement(radians), current(radians) {}
    // Steps forward from the last count, or replays from the placement for an earlier one that
    // precedes the settled rotation. Repeating a count does no work.
    Position3 after(std::uint32_t rounds);

private:
    Position3 placement, current;
    std::uint32_t done{};
    bool settled{};  // calcRPY gives the current rotation back, so further rounds keep it
};

}  // namespace native::course
