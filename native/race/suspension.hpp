#pragma once

#include "course_physics.hpp"

namespace native::course {

using Transform3 = std::array<float, 12>;

// A point in a row-major pose, in PSMTXMultVec's order.
Position3 localToWorld(const Transform3& pose, Position3 point);

struct WheelGeometry {
    Position3 anchor{};
    float stiffness{}, damping{}, travel{}, radius{}, contactRadius{};
};

struct BodySphere {
    Position3 center{};
    float radius{};
    bool wallsOnly{};
};

struct KartGeometry {
    // kartParam supplies the axle layout. Without it a kart has four wheels and a bike two.
    explicit KartGeometry(std::span<const std::uint8_t> bsp, std::span<const std::uint8_t> bikeParts = {},
                          unsigned vehicleId = 0, std::span<const std::uint8_t> kartParam = {});
    bool bike{}, fixedFork{};
    Position3 handlebar{}, handlebarAngles{};
    float clearance{}, angularFactor{}, radius{};
    // KartPhysics+0xFC (0x805B883C, 0x805B8970): half the longest reach along the body axis,
    // |center z| + radius, over the enabled collision spheres. The fall boundary sensor leans by it.
    float halfLength{};
    Position3 dimensions{}, massOffset{};
    // Hub slots 0 and 1 are front left and right, 2 and 3 rear. Only the active slots carry a
    // wheel: all four on a kart, 0 and 2 on a bike, and 0, 2 and 3 on the three-wheel kart.
    std::array<WheelGeometry, 4> wheels{};
    std::array<unsigned, 4> hubSlots{};
    unsigned hubCount{};
    std::span<const unsigned> activeHubs() const { return {hubSlots.data(), hubCount}; }
    std::array<BodySphere, 16> body{};
    unsigned bodyCount{};
};

struct SpringForce {
    Position3 anchor{}, linear{}, rotational{};
};

struct WheelState {
    Position3 center{}, offset{}, previousProbe{};
    float length{}, tireRadius{};
    bool initial{true};

    void reset(const WheelGeometry&, const Transform3& pose);
};

// A crush press on the wheels (0x8059A278, 0x80599690): y is the kart's Y scale (KartMove+0x168),
// which lowers the mount and shortens the tire's reach, and travel the suspension travel scale.
// The tire keeps its own radius and the query its contact radius.
struct WheelPress {
    float y{1}, travel{1};
};

struct Suspension {
    // candidate is the hub before the course correction, which resolve() adds for a floor.
    Position3 anchor{}, down{}, candidate{}, probe{};
    GroundContact contact{};
    float radius{};

    static Suspension cast(const CourseQuery& course, const WheelGeometry&, const WheelState&, const Transform3& pose,
                           float scale = 1, Position3 lateral = {}, WheelPress press = {});
    // The cast's geometry before its course query.
    static Suspension place(const WheelGeometry&, const WheelState&, const Transform3& pose, float scale = 1,
                            Position3 lateral = {}, WheelPress press = {});
    // The hub after the course correction, which it takes only from a floor.
    Position3 hub() const;
    // The hub's travel along the down axis from the uncorrected anchor. A negative value means
    // the floor pushed the wheel past its anchor: it bottoms out (0x80599690).
    float reach() const;
    // WheelPhysics +0x60 (0x80599690): the tire's bottom below the corrected hub, at the radius
    // the wheel had before this update eased it.
    Position3 tireBottom(float tireRadius, float scale = 1) const;
    SpringForce resolve(const WheelGeometry&, WheelState&, float verticalSpeed, float maxForce,
                        Position3 bodyCorrection = {}, float scale = 1, WheelPress press = {}) const;
};

}  // namespace native::course
