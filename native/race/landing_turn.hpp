#pragma once

#include <optional>

#include "physics_math.hpp"

namespace native::course {

// KartMove+0xA0, a turn in degrees that the direction update adds to the drift angles. A landing
// after three or more airborne updates (0x8057D398) keeps the drive direction projected onto the
// new ground (+0x50). After that update's direction step (0x8057A724) the angle from the drive
// direction to the kept one is added, negative when their cross product points below the smoothed
// up vector. Every direction update then eases the turn 2 toward zero.
inline float easeLandingTurn(float turn, Position3 direction, const std::optional<Position3>& landing, Position3 up) {
    if (landing) {
        const Position3& to = *landing;
        const Position3 side{direction[1] * to[2] - direction[2] * to[1], direction[2] * to[0] - direction[0] * to[2],
                             direction[0] * to[1] - direction[1] * to[0]};
        turn += std::abs(math::separationAngle(direction, to)) * (math::dot(side, up) < 0 ? -1.f : 1.f);
    }
    if (turn > 0) return std::max(0.f, turn - 2);
    if (turn < 0) return std::min(0.f, turn + 2);
    return turn;
}

}  // namespace native::course
