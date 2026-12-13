#pragma once

#include "suspension.hpp"
#include "water.hpp"

namespace native::course {

struct Orientation {
    float x{}, y{}, z{}, w{1};
    // EGG::Quatf::setRPY (0x80239F58): Z, then Y, then X, in radians, with EGG::Math sin and cos.
    static Orientation fromRollPitchYaw(float roll, float pitch, float yaw);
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
    // KartCollide+0x2C bit 4: type 7 on a wheel query. The body's is cleared by 0x80571634, which
    // runs between the body and wheel queries.
    bool wheelRamp{};
    int rampVariant{-1};  // status +0x74 from the last floor query, -1 when it had no ramp
    int jumpVariant{-1};  // status +0x78 from the last query with a jump pad
    void add(const GroundContact&, bool wheel);
};

struct BodyContact {
    Position3 wallNormal{}, floorNormal{}, velocity{}, arm{}, displacement{};
    std::uint16_t wallAttribute{}, floorAttribute{};
    std::uint32_t types{};          // every collision type the body spheres touched
    std::uint16_t deepestFloor{};  // attribute of the deepest floor face over all spheres
    // The spheres share one ColInfo (0x805B6724), so the movement vector with the highest +0x50
    // over all of them wins.
    std::optional<Position3> movement{};
    float movementDepth{};
    bool wall{}, floor{};
    // Some sphere touched a face it accepts, a soft wall that a wall-only sphere sets apart
    // included. Only then does 0x805B6724 leave the body's speed and handling to the hit.
    bool touched{};
    // processBody (0x8056E764) found a sphere's deepest wall with attribute bit 15 (flag 0x200).
    bool soft{};
    // Collision flags 0x2 or 0x40: a wall other than a lone type 28 face (0x805B6B88).
    bool sideWall{};
    // The highest corner strength of a sphere whose wall processBody found (checkNeighborhood).
    float cornerPeak{};
    float cornerPush{};
    int cannon{-1};  // cannon trigger variant from the last body sphere touching one
    std::uint8_t water{};  // WaterFlag bits of every body sphere's moving water contact
    SurfaceFlags surfaces;
};

// EGG::Quatf::slerpTo with the game's sine table.
Orientation slerp(Orientation from, Orientation to, float t);

using BodyProbes = std::array<Position3, 16>;

// A crush press's Y on a body sphere's local center; X and Z stay. The queries place it as
// Kart::Hitbox::update (0x805B7FBC) does: below 1 the center scales and rises by the lost share of
// the radius, so the sphere's bottom drops to Y times its height. The next update's sweep starts
// come from setLastPos (0x805B80A8), which raises the unscaled center by the same share instead.
// Above 1 both only scale the center.
Position3 pressedCenter(const BodySphere&, float pressY);
Position3 sweptCenter(const BodySphere&, float pressY);
// Every sphere's sweptCenter in the kart's final pose of an update (0x805730D4 at the end of
// 0x80596CFC), the sweep starts of the next update's body queries.
BodyProbes sweptProbes(const KartGeometry&, const Transform3& pose, float pressY);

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
    // The body query centers, pressed by pressY.
    BodyProbes centers(const KartGeometry&, float pressY = 1) const;
    // While a steep soft wall holds, its normal drops some wall hits (dropsSteepWall).
    BodyContact collide(const CourseQuery&, const KartGeometry&, BodyProbes& previous, float pressY = 1,
                        std::optional<Position3> steepNormal = std::nullopt);
    void applyImpulse(const BodyContact&, bool boosting = false);
    void addSpring(const SpringForce&, bool suppressPitch = false);
    void applyGrip(const TireContact&);
};

}  // namespace native::course
