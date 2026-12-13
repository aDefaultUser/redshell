#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "analytic_floors.hpp"
#include "belts.hpp"
#include "course_platforms.hpp"
#include "kinoko.hpp"
#include "object_clock.hpp"

namespace native::course {

using Position3 = std::array<float, 3>;

// The deepest face of one KCL type that a query touched, as Field::findClosestCollisionEntry
// returns it for that type.
struct ClosestFace {
    float depth{};
    std::uint16_t attribute{};
    explicit operator bool() const { return depth > 0; }
    unsigned variant() const { return (attribute >> 5) & 7; }
};

// Faces with attribute bit 15 that a query with a soft wall record sets apart from its result
// (CourseColManager::doCheckWithFullInfo, 0x807C3258): their pushes as a box, and the deepest.
struct SoftWallContact {
    Position3 low{}, high{}, normal{};
    float depth{};
    explicit operator bool() const { return depth > 0; }
};

struct GroundContact {
    Position3 low{}, high{}, displacement{}, floorNormal{}, wallNormal{};
    float floorDepth{}, wallDepth{}, cornerStrength{};
    std::uint32_t types{};
    std::uint16_t floorAttribute{}, wallAttribute{};
    int audienceZone{-1};
    int cannonVariant{-1};  // KCL variant of the deepest cannon trigger, which selects the CNPT
    // The deepest boost ramp, jump pad and half-pipe faces, whose variants KartCollide::processFloor
    // takes regardless of which floor is deepest overall.
    ClosestFace ramp, jumpPad, halfPipe;  // types 7, 8 and 19
    // Field::ColInfo +0x3C and +0x50: the velocity a belt object gives the deepest type 21 face,
    // when one serves its variant, and that face's depth.
    std::optional<Position3> belt{};
    float beltDepth{};
    SoftWallContact softWall;
    explicit operator bool() const { return types != 0; }
};

struct DriverState {
    Position3 position{}, forward{0, 0, 1}, up{0, 1, 0}, velocity{}, direction{0, 0, 1};
    float speed{};
    bool wallContact{};
    float speedRatio{};
    Position3 wallImpact{};
    float kartImpactSide{};
    bool airborne{};
    bool boosting{};
    unsigned boostSlot{};
    Position3 travelDirection{};
    float handlebarYaw{};
    bool hasHandlebarYaw{};
    bool wheelie{};
    int audienceZone{-1};
    // A kart bump this step and its impulse along the body's forward axis (CPU offsets).
    bool bumped{};
    float bumpForward{};
    bool tricking{};  // a trick is in progress, from its start to the landing
    // The CNPT index while a cannon carries the kart, and the landing phase that follows.
    int cannon{-1};
    bool afterCannon{};
};

// Per-tick offline CPU control. CPUs steer by
// rotating the body toward target, not through the stick: visualStick only feeds the
// model's steering animation and never reaches physics.
struct CpuInput {
    std::optional<Position3> target{};
    std::optional<float> speedCap{};  // replaces the kart's base speed in the speed limit
    int startBoost{};                 // -1 burnout, 0 none, 1..5 launch for 10, 20, 30, 45, 70 frames
    float visualStick{};
    bool drifting{};
    float rateScale{1};  // heading step multiplier, 2 while correcting a blocked route
};

struct DriverInput {
    bool accelerate{};
    float steering{};
    bool racing{};
    bool wheel{};
    bool brake{}, drift{};
    std::optional<CpuInput> cpu{};
    // The trick direction on the update it is requested, separate from the stick: 0 none, 1 up,
    // 2 down, 3 left, 4 right. Players send a fresh press only (0x805201B0) and ghosts their
    // recorded value. A bike's wheelie starts on up and ends on down (0x80588798).
    std::uint8_t trick{};
    // The analog stick's vertical axis, positive up, apart from the D-pad and trick controls.
    // A recording stores (v - 7) / 7.
    float vertical{};
};

// A drivable course object with its own collision file, placed in course space.
struct ObjectCollision {
    std::span<const std::uint8_t> kcl;
    Position3 position{}, rotationDegrees{}, scale{1, 1, 1};
};

// The lower-case collision file name of a fixed drivable object, or empty if it has none.
std::string objectCollisionFile(std::uint16_t objectId, std::uint16_t firstSetting);

// Delfino Square's tilting half-bridge (object 511, TownBridgeDS). Its settings are the maximum
// tilt in degrees, the travel duration, the raised hold and the lowered hold, all signed.
struct BridgeCollision {
    static constexpr std::uint16_t objectId = 511;
    static constexpr const char* files[3]{"townbridgeds3.kcl", "townbridgeds2.kcl", "townbridgeds.kcl"};
    std::array<std::span<const std::uint8_t>, 3> kcl{};  // in the order of files
    Position3 position{}, rotationDegrees{};
    std::array<std::int16_t, 4> settings{};
};

// What a tilting bridge shows on one update, for drawing it the same way.
struct BridgePose {
    float tilt{};       // degrees, signed
    float frame{};      // model animation frame, 89 at 45 degrees
    Position3 radians{};  // the rotation that places its collision
};

// A moving drivable object and its own collision file, empty for the twisted road.
struct PlatformCollision {
    Platform platform;
    std::span<const std::uint8_t> kcl;
};

// Every course object that adds collision or a surface velocity, as one race loads them.
struct CourseObjects {
    std::vector<ObjectCollision> fixed;
    std::vector<BridgeCollision> bridges;
    std::vector<PlatformCollision> platforms;
    std::vector<KinokoCollision> kinoko;
    std::vector<AnalyticFloors::Placement> analytic;
    std::vector<BeltObject> belts;
};

// How a query treats faces with attribute bit 15. Wheels and the wall-only body spheres pass a
// soft wall record (805B6F4C, 805B6724), which takes those faces out of the result.
enum class SoftWalls { counted, setApart };

class CoursePhysics {
public:
    static constexpr std::uint32_t floorMask = 0x20e80fff, wallMask = 0xd010f000, kartMask = 0xeaf8bdff;
    static constexpr std::uint32_t audienceMask = 1u << 24, cannonMask = 1u << 17;
    explicit CoursePhysics(std::span<const std::uint8_t> kcl, const CourseObjects& objects = {});
    // Moves every timed object to its state after the object update of this clock, before any
    // kart queries the course. This is the only way objects move.
    void advance(const ObjectClock&);
    const ObjectClock& clock() const { return objectClock; }
    std::span<const BridgePose> bridgePoses() const { return poses; }
    Position3 spawnPosition(Position3 grid, float clearance) const;
    GroundContact sphere(Position3 center, Position3 previous, float radius, std::uint32_t mask = kartMask,
                         SoftWalls soft = SoftWalls::counted) const;

private:
    struct Prism {
        Position3 origin, normal;
        std::array<Position3, 3> edge;
        float height;
        std::uint16_t attribute;
    };
    // A collision file's faces and octree, searched in its own coordinates.
    struct Grid {
        std::vector<Prism> prisms;
        std::vector<std::uint8_t> tree;
        Position3 origin{};
        std::array<std::uint32_t, 3> bounds{};
        unsigned cellShift{}, yShift{}, zShift{};
        float thickness{};
    };
    static Grid readGrid(std::span<const std::uint8_t> kcl);
    static std::optional<Grid> objectGrid(std::span<const std::uint8_t> kcl);
    // A route rotation in degrees as Z * Y * X, with plain sine and cosine.
    struct RouteRotation {
        Position3 sine{}, cosine{};
        explicit RouteRotation(Position3 degrees = {});
        Position3 rotate(Position3) const;
        Position3 unrotate(Position3) const;
    };
    struct Bridge {
        std::array<Grid, 3> stages;
        Position3 position{}, radians{};
        bool negative{};  // the original Y rotation is negative, which tilts the other way
        float tilt{};
        std::int32_t travel{}, raised{}, lowered{};
        unsigned stage{};
        // Row major, local to course and back. The table trigonometry leaves the rotation
        // slightly off orthonormal, so the way back is its true inverse, not the transpose.
        std::array<float, 9> rotation{1, 0, 0, 0, 1, 0, 0, 0, 1}, inverse{1, 0, 0, 0, 1, 0, 0, 0, 1};
    };
    // A fixed drivable object's own collision grid, which is searched in object coordinates.
    struct ObjectMesh {
        Position3 position, scale;
        RouteRotation rotation;
        Position3 origin;
        std::array<std::uint32_t, 3> bounds;
        unsigned cellShift, yShift, zShift;
        float thickness;
        std::vector<std::uint8_t> tree;
        std::size_t first, count;  // the object's faces in objectPrisms, in file order
        Position3 local(Position3 world) const;
    };
    // A rock or crane keeps its faces in file space under a uniform scale from the route's Y
    // scale, as ObjColMgr does. Its position follows the platform on every update.
    struct MovingMesh {
        Grid grid;
        Platform platform;
        RouteRotation rotation;
        Position3 position{};
    };
    // A mushroom keeps its faces local like a bridge, at its collision manager's scale.
    struct Kinoko {
        KinokoCollision placement;
        Grid grid;
        KinokoMotion motion;
        ObjectFrame frame;
    };
    class Accumulator;
    float penetration(const Prism&, Position3 center, Position3 movement, float radius, bool stationary,
                      float limit) const;
    void addObject(const ObjectCollision&);
    void tiltBridges(std::int32_t counter);
    void updateKinoko(std::uint32_t updates);

    Grid course;
    std::vector<ObjectMesh> meshes;
    std::vector<Prism> objectPrisms;  // in course space; a skipped face keeps zero height
    std::vector<Bridge> bridges;
    std::vector<BridgePose> poses;
    std::vector<MovingMesh> movingMeshes;
    std::vector<Platform> twistedWays;
    std::vector<Kinoko> kinoko;
    std::uint32_t kinokoUpdates{};
    std::vector<AnalyticFloors::Placement> analytic;
    Belts belts;
    ObjectClock objectClock;
};

}  // namespace native::course
