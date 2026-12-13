#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "object_clock.hpp"

namespace native::course {

using Position3 = std::array<float, 3>;

// A drivable route object that moves: 503 VolcanoRock1 (8081A198), 507 Crane (807FE658) and
// 510 TwistedWay (80813BD4). Rocks and cranes translate a collision file of their own. The
// twisted road has no collision file and computes its contacts from the same twist as its bones.
// Rocks and the twisted road follow the race timer; cranes count object updates.
class Platform {
public:
    enum class Kind { volcanoRock, crane, twistedWay };
    static constexpr unsigned firstTwistedJoint = 3, twistedJoints = 18;

    static std::optional<Platform> make(std::uint16_t objectId, Position3 position, Position3 rotationDegrees,
                                        Position3 scale, const std::array<std::uint16_t, 8>& settings);
    Kind kind() const { return type; }
    // The lower-case collision file of a rock or crane, empty for the twisted road.
    std::string collisionFile() const;
    Position3 origin() const { return start; }
    Position3 rotationDegrees() const { return rotation; }
    Position3 scale() const { return size; }

    // Where a rock or crane stands after the object update at this clock. Before any update the
    // rock already stands at its first sample and the crane at its route position.
    Position3 position(const ObjectClock&) const;
    // The change of position over this clock's update, which a rock (0x8081A370) and a crane
    // (0x807FE7EC) hand their collision as its movement vector.
    Position3 movement(const ObjectClock&) const;
    // Rotation of twisted joints 3 to 20 about their X axes, in degrees, as drawn at this clock.
    std::array<float, twistedJoints> jointDegrees(const ObjectClock&) const;
    // Twist in radians at a course offset along Z, as the collision query of this clock sees it.
    // Before the race the road and its walls stay level, though the central post still turns.
    float roadTwist(float localZ, const ObjectClock&) const;
    float postTwist(const ObjectClock&) const;

private:
    Kind type{};
    Position3 start{}, rotation{}, size{1, 1, 1};
    std::array<std::int16_t, 8> setting{};
    Position3 offset(float cosineA, float cosineB, Position3 axisA) const;
};

}  // namespace native::course
