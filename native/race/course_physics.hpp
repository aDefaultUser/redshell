#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "analytic_floors.hpp"
#include "belts.hpp"
#include "course_extensions.hpp"
#include "course_platforms.hpp"
#include "kinoko.hpp"
#include "moving_objects.hpp"
#include "object_clock.hpp"
#include "sea.hpp"
#include "timed_objects.hpp"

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
    // Record +0x18, as ColInfo's own (0x807909A8).
    Position3 displacement() const { return {low[0] + high[0], low[1] + high[1], low[2] + high[2]}; }
};

struct GroundContact {
    Position3 low{}, high{}, displacement{}, floorNormal{}, wallNormal{};
    float floorDepth{}, wallDepth{}, cornerStrength{};
    std::uint32_t types{};
    std::uint16_t floorAttribute{}, wallAttribute{};
    int audienceZone{-1};
    int cannonVariant{-1};  // KCL variant of the deepest cannon trigger, which selects the CNPT
    int waterVariant{-1};   // KCL variant of the deepest moving water face (type 11)
    // The deepest boost ramp, jump pad and half-pipe faces, whose variants KartCollide::processFloor
    // takes regardless of which floor is deepest overall.
    ClosestFace ramp, jumpPad, halfPipe;  // types 7, 8 and 19
    ClosestFace fallBoundary;             // type 16, whose variant the stationary fall sensor reads
    // The deepest face of types 12, 15, 20, 30 and 31, the wall KartCollide::processBody looks up.
    ClosestFace bodyWall;
    // Field::ColInfo +0x3C and +0x50: the movement vector of whichever source last raised +0x50,
    // and that value. A belt object offers the deepest type 21 face's depth, an object with its
    // own collision file its deepest floor (ColInfo::transformInfo, 0x807C26AC), and the roulette
    // and quicksand their own. Empty while nothing raised it; wheels and the body take any vector,
    // zero included (0x805B6F4C).
    std::optional<Position3> movement{};
    float movementDepth{};
    SoftWallContact softWall;
    // The moving drivable object (CoursePhysics::supportFrame) whose own collision gave the
    // deepest floor, or none when the course, a fixed object, a bridge, a crane, the twisted road,
    // a placed falling piece file or a surface without a collision file did. Equal depths keep the
    // earlier floor, as floorDepth does.
    std::optional<std::size_t> support{};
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
    // A kart bump this step and its impulse along the body's lateral axis, pose column 0 (CPU offsets).
    bool bumped{};
    float bumpLateral{};
    bool tricking{};  // a trick is in progress, from its start to the landing
    // The CNPT index while a cannon carries the kart, and the landing phase that follows.
    int cannon{-1};
    bool afterCannon{};
    // Status the CPU control reads on the next update: KartState +4 bits 3 (manual drift), 19
    // (hop), 23 (first airborne update) and 30 (jump pad), the manual drift's outside angle in
    // degrees (KartMove+0x9C) and a speed above the drift threshold (0x8057EA94).
    bool drifting{}, hopping{}, airStart{}, jumpPad{}, driftSpeed{};
    float driftAngle{};
    // KCL type 18 under the fall boundary sensor on this update, which redirects a CPU's route
    // on its next update. Clear after a reset, a relocation and while a cannon carries the kart.
    bool routeTrigger{};
};

// Per-tick offline CPU control. CPUs steer by rotating the body toward target. Only a drift
// passes a physical stick (DriverInput::steering); visualStick feeds the model's steering
// animation and never reaches physics.
struct CpuInput {
    std::optional<Position3> target{};
    std::optional<float> speedCap{};  // replaces the kart's base speed in the speed limit on the ground
    int startBoost{};                 // -1 burnout, 0 none, 1..5 launch for 10, 20, 30, 45, 70 frames
    float visualStick{};
    bool drifting{};     // the drift state's heading rate (0.05) and drive direction
    float rateScale{1};  // heading step multiplier, 2 while correcting a blocked route
    bool correcting{};   // the same correction (status +8 bit 26), which lets a water current only decay
    float turn{};        // radians about the smoothed up vector before the heading step
};

struct DriverInput {
    bool accelerate{};
    float steering{};
    bool racing{};
    bool wheel{};
    bool brake{}, drift{};
    // Retro Rewind's dedicated brake drift input (controller and RKG button bit 0x10, 803C9060):
    // a recording's own bit, or a live player's accelerate, brake and drift held together.
    bool brakeDrift{};
    std::optional<CpuInput> cpu{};
    // The trick direction on the update it is requested, separate from the stick: 0 none, 1 up,
    // 2 down, 3 left, 4 right. Players send a fresh press only (0x805201B0) and ghosts their
    // recorded value. A bike's wheelie starts on up and ends on down (0x80588798).
    std::uint8_t trick{};
    // The analog stick's vertical axis, positive up, apart from the D-pad and trick controls.
    // A recording stores (v - 7) / 7.
    float vertical{};
};

// A drivable course object with its own collision file. Its collision stays in the object's frame
// at the KMP Y scale, whatever the X and Z scales are.
struct ObjectCollision {
    std::span<const std::uint8_t> kcl;
    Position3 position{}, rotationDegrees{}, scale{1, 1, 1};
    std::uint16_t row{ObjectPresence::noRow};  // course route object, for its presence
};

// The lower-case collision file name of a fixed drivable object, or empty if it has none.
std::string objectCollisionFile(std::uint16_t objectId);

// Delfino Square's tilting half-bridge (object 511, TownBridgeDS). Its settings are the maximum
// tilt in degrees, the travel duration, the raised hold and the lowered hold, all signed.
struct BridgeCollision {
    static constexpr std::uint16_t objectId = 511;
    static constexpr const char* files[3]{"townbridgeds3.kcl", "townbridgeds2.kcl", "townbridgeds.kcl"};
    std::array<std::span<const std::uint8_t>, 3> kcl{};  // in the order of files
    Position3 position{}, rotationDegrees{};
    std::array<std::int16_t, 4> settings{};
    std::uint16_t row{ObjectPresence::noRow};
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
    std::uint16_t row{ObjectPresence::noRow};
};

// A moving object and the collision file it carries in its own frame.
struct MovingCollision {
    MovingObject object;
    std::span<const std::uint8_t> kcl;
    std::uint16_t row{ObjectPresence::noRow};
};

// A falling piece and its intact, "b" and "c" collision files, each possibly absent.
struct FallingPieceCollision {
    FallingPiece piece;
    std::array<std::span<const std::uint8_t>, 3> kcl{};
    std::uint16_t row{ObjectPresence::noRow};
};

// Every course object that adds collision or a surface velocity, as one race loads them.
struct CourseObjects {
    std::vector<ObjectCollision> fixed;
    std::vector<BridgeCollision> bridges;
    std::vector<PlatformCollision> platforms;
    std::vector<KinokoCollision> kinoko;
    std::vector<AnalyticFloors::Placement> analytic;
    std::vector<BeltObject> belts;
    std::vector<MovingCollision> moving;
    std::vector<FallingPieceCollision> pieces;
    std::optional<SeaLevel> sea;  // the course's water level object, if any
};

// How a query treats faces with attribute bit 15. Wheels and the wall-only body spheres pass a
// soft wall record (805B6F4C, 805B6724), which takes those faces out of the result.
enum class SoftWalls { counted, setApart };

class CoursePhysics {
public:
    static constexpr std::uint32_t floorMask = 0x20e80fff, wallMask = 0xd010f000, kartMask = 0xeaf8bdff;
    static constexpr std::uint32_t audienceMask = 1u << 24, cannonMask = 1u << 17, waterMask = 1u << 11;
    static constexpr std::uint32_t bodyWallMask = 0xc0109000;
    explicit CoursePhysics(std::span<const std::uint8_t> kcl, const CourseObjects& objects = {});
    // Moves every timed object to its state after the object update of this clock, before any
    // kart queries the course. This is the only way objects move.
    void advance(const ObjectClock&);
    const ObjectClock& clock() const { return objectClock; }
    // Which racers collide with each conditional object from this update (enable.cobj). Set it
    // with advance, before any kart queries the course.
    void setPresence(ObjectPresence presence) { objectPresence = std::move(presence); }
    const ObjectPresence& presence() const { return objectPresence; }
    std::span<const BridgePose> bridgePoses() const { return poses; }
    // The water level karts test their tires against after this update's object update, none on
    // a course without a level object.
    std::optional<float> seaLevel() const { return seaHeight; }
    Position3 spawnPosition(Position3 grid, float clearance) const;
    // A racer's query leaves out objects its own standing hides. Unscoped queries leave out only
    // what the broad search does.
    GroundContact sphere(Position3 center, Position3 previous, float radius, std::uint32_t mask = kartMask,
                         SoftWalls soft = SoftWalls::counted, unsigned racer = ObjectPresence::unscoped) const;

    // The collision frame and scale of a query's support (GroundContact::support) after the
    // latest object update, for what rests on it.
    struct SupportFrame {
        ObjectFrame frame;
        float scale{1};
        Position3 toLocal(Position3) const;
        Position3 toCourse(Position3) const;
    };
    SupportFrame supportFrame(std::size_t) const;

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
        std::uint16_t row{ObjectPresence::noRow};
    };
    // A crane keeps its faces in file space under a uniform scale from the route's Y scale, as
    // ObjColMgr does. Its position follows the platform on every update.
    struct MovingMesh {
        Grid grid;
        Platform platform;
        RouteRotation rotation;
        Position3 position{}, movement{};
        std::uint16_t row{ObjectPresence::noRow};
    };
    // A collision file kept in its object's frame (Field::ObjColManager): queries enter through
    // the inverse of the pose's makeRT and shrink by the collision scale. The movement vector
    // (+0x68) is what the object's update last handed it, zero for objects that never do.
    struct LocalMesh {
        Grid grid;
        ObjectFrame frame;
        float scale{1};
        bool removed{};  // its object has left the course
        Position3 movement{};
    };
    // A fixed object's collision (ObjectKCL, 0x8081AA58 and 0x8081AB4C): makeRT of its placement
    // and the scale its +0x130 hook returns, the KMP Y scale.
    struct Fixed {
        LocalMesh mesh;
        std::uint16_t row{ObjectPresence::noRow};
    };
    // A mushroom keeps its faces local like a bridge, at its collision manager's scale.
    struct Kinoko {
        KinokoCollision placement;
        LocalMesh mesh;
        KinokoMotion motion;
    };
    struct Mover {
        MovingObject object;
        LocalMesh mesh;
        std::uint16_t row{ObjectPresence::noRow};
    };
    // A rock queries like a mushroom, at the route's Y scale, from where the platform stands.
    struct Rock {
        Platform platform;
        LocalMesh mesh;
        std::uint16_t row{ObjectPresence::noRow};
    };
    // A falling piece's intact, "b" and "c" files. The first two follow the piece, the last stays
    // at the placement.
    struct Piece {
        FallingPiece piece;
        std::array<std::optional<LocalMesh>, 3> meshes;
        std::uint16_t row{ObjectPresence::noRow};
        PieceRotation rotation;
    };
    class Accumulator;
    // Supports are numbered over mushrooms, rocks, falling pieces (the files that follow the
    // piece) and moving objects, in that order.
    const LocalMesh* supportMesh(std::size_t) const;
    float penetration(const Prism&, Position3 center, Position3 movement, float radius, bool stationary,
                      float limit) const;
    void tiltBridges(std::int32_t counter);
    void updateKinoko(std::uint32_t updates);

    Grid course;
    std::vector<Fixed> fixed;
    std::vector<Bridge> bridges;
    std::vector<BridgePose> poses;
    std::vector<MovingMesh> movingMeshes;
    std::vector<PlatformCollision> twistedWays;
    std::vector<Kinoko> kinoko;
    std::uint32_t kinokoUpdates{};
    std::vector<Mover> movers;
    std::vector<Rock> rocks;
    std::vector<Piece> pieces;
    std::vector<AnalyticFloors::Placement> analytic;
    Belts belts;
    ObjectClock objectClock;
    ObjectPresence objectPresence;
    std::optional<SeaLevel> sea;
    std::optional<float> seaHeight;
};

// One racer's view of the course for every query of its own update: the shared collision with
// that racer's object presence. Retro Rewind scopes each kart query to its player, nested
// queries included (803CA9C0, 803CAC18, 803CFF70).
class CourseQuery {
public:
    CourseQuery(const CoursePhysics& physics, unsigned racer) : course(&physics), racer(racer) {}
    GroundContact sphere(Position3 center, Position3 previous, float radius,
                         std::uint32_t mask = CoursePhysics::kartMask, SoftWalls soft = SoftWalls::counted) const {
        return course->sphere(center, previous, radius, mask, soft, racer);
    }
    const CoursePhysics& physics() const { return *course; }

private:
    const CoursePhysics* course;
    unsigned racer;
};

}  // namespace native::course
