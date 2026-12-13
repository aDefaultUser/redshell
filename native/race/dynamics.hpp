#pragma once

#include "suspension.hpp"

namespace native::course {

struct Orientation {
    float x{}, y{}, z{}, w{1};
    Position3 rotate(Position3) const;
    Position3 inverseRotate(Position3) const;
    Transform3 transform(Position3 origin) const;
    Orientation operator*(Orientation) const;
    void normalize();
};

struct TireContact {
    Position3 normal{}, velocity{}, arm{}, tireVelocity{}, forward{}, driveDirection{};
    float longitudinalGrip{.1f}, lateralGrip{.8f};
    bool angularGrip{true};
};

// The special surfaces that KartCollide::processFloor (8056EA04) finds over one update's body and
// wheel queries, in that order. Only a query that also touched a general floor counts. The
// deepest general floor picks the surface table row, but these come from the query's own masks
// and the deepest face of each special type.
struct SurfaceFlags {
    bool floor{};    // some query touched a general floor
    bool panel{};    // KartMove+0x250 bit 0: a wheel on type 6, or any query on half-pipe variant 1
    bool ramp{};     // bit 1: type 7 on any query
    bool jumpPad{};  // bit 2: type 8 on any query, before the kart state may suppress it
    int rampVariant{-1};  // status +0x74 from the last floor query, -1 when it had no ramp
    int jumpVariant{-1};  // status +0x78 from the last query with a jump pad
    void add(const GroundContact&, bool wheel);
};

struct BodyContact {
    Position3 wallNormal{}, floorNormal{}, velocity{}, arm{}, displacement{};
    std::uint16_t wallAttribute{}, floorAttribute{};
    std::uint32_t types{};          // every collision type the body spheres touched
    std::uint16_t deepestFloor{};  // attribute of the deepest floor face over all spheres
    // The spheres share one ColInfo (0x805B6724), so the deepest belt face over all of them wins.
    std::optional<Position3> belt{};
    float beltDepth{};
    bool wall{}, floor{};
    float cornerPush{};
    int cannon{-1};  // cannon trigger variant from the last body sphere touching one
    SurfaceFlags surfaces;
};

// EGG::Quatf::slerpTo with the game's sine table.
Orientation slerp(Orientation from, Orientation to, float t);

using BodyProbes = std::array<Position3, 16>;

struct RigidBody {
    explicit RigidBody(const KartGeometry&);
    Position3 position{}, external{}, acceleration{}, local{}, angular{}, conveyor{}, drift{}, water{};
    Position3 velocity{}, steering{}, force{}, torque{}, drive{}, up{0, 1, 0};
    Position3 bikeUp{0, 1, 0};
    Orientation rotation{}, orientation{}, lean{}, extra{};
    // KartPhysics special rotations: one for this update, one that eases out after it.
    Orientation stunt{}, stuntDecay{};
    float gravity{-1.3f}, speed{}, stabilization{.1f}, tractionSpeed{}, yawDamping{.9f};
    Position3 inverseInertia{};
    float angularFactor{};
    bool bike{};

    void integrate(float maxSpeed = 120);
    BodyProbes centers(const KartGeometry&) const;
    BodyContact collide(const CoursePhysics&, const KartGeometry&, BodyProbes& previous);
    void applyImpulse(const BodyContact&, bool boosting = false);
    void addSpring(const SpringForce&, bool suppressPitch = false);
    void applyGrip(const TireContact&);
};

}  // namespace native::course
