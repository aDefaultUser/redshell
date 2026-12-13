#pragma once

#include <algorithm>
#include <string_view>

#include "cannon.hpp"
#include "dynamics.hpp"
#include "half_pipe.hpp"
#include "trick.hpp"

namespace native::course {
std::string_view vehicleBsp(unsigned vehicleId);

// Where player index slot reappears at a JGPT marker (0x80584044): the marker's rotation turns
// lanes of 150 to the side and rows of 300 behind, and the kart starts 700 above. Solo time
// trials skip both offsets.
Position3 respawnPosition(Position3 marker, Position3 rotationDegrees, unsigned slot, bool solo = false);

// The engine class's speed effects. The performance factor (0.8, 0.9 or 1) scales only the base
// speed. Retro Rewind's hook at 803D0934 multiplies the statistics and several speed constants by
// its class multiplier times the course's STGI factor (scale), and fixes the mass at 6 in 200cc
// and 500cc (heavy).
struct SpeedClass {
    constexpr SpeedClass(float performanceFactor = 1, float multiplier = 1, bool heavyClass = false)
        : performance(performanceFactor), scale(multiplier), heavy(heavyClass) {}
    float performance, scale;
    bool heavy;
};

// transmission is Retro Rewind's two-bit handling mode (803D2BB8): 0 keeps each vehicle's own
// drift type, 1 makes every vehicle drift inside, 2 only bikes and 3 makes bikes drift outside.
// automatic is the selected control mode, the one every reset starts from.
struct DriverStats {
    DriverStats(std::span<const std::uint8_t> kartTable, std::span<const std::uint8_t> driverTable, unsigned vehicle,
                unsigned driver, SpeedClass speedClass, unsigned transmission = 0, bool automatic = true,
                bool retro = false);

    // Turn and drift tightness and the outside drift limit of manual or automatic controls.
    struct Steering {
        float handling{}, driftRate{}, driftLimit{};
    };
    const Steering& controls(bool automaticControls) const { return steering[automaticControls]; }

    bool automatic{}, retro{};
    unsigned weightClass{};
    float mass{}, bumpTorque{};
    // KartMove+0x2C (120), the slot 0 boost acceleration (3) and the drift speed fraction (0.55).
    float hardSpeedLimit{120}, boostAcceleration{3}, driftThreshold{.55f};
    // A boost panel's minimum speed limit: 115 times the class scale, then the engine factor.
    float performance{1}, boostFloor{115};
    float topSpeed{}, maxLift{}, turnSpeed{}, tilt{}, response{};
    float driftResponse{}, driftDecay{};
    std::array<Steering, 2> steering{};
    std::array<float, 4> acceleration{};
    std::array<float, 3> knots{};
    std::array<float, 2> driftAcceleration{};
    float driftKnot{};
    unsigned driftType{}, miniTurbo{};
    std::array<float, 32> surfaceSpeed{}, surfaceHandling{};
};

class Driver {
public:
    Driver(const CoursePhysics&, const KartGeometry&, const DriverStats&, Position3 grid, Position3 rotationDegrees);
    void reset(Position3 grid, Position3 rotationDegrees);
    const DriverState& advance(DriverInput input);
    static void advanceAll(std::span<Driver* const> drivers, std::span<const DriverInput> inputs);
    // Enable cannon triggers. The course must outlive the driver.
    void useCannons(const race::CannonCourse& course) { cannons = &course; }
    // From a cannon trigger through the flight's exit tick. A trigger is ignored while falling or
    // lowering, and a fall start is ignored here.
    bool inCannon() const { return pendingCannon >= 0 || flight.active(); }
    // A mushroom (0x8057F3D8): KartBoost slot 2, the boost panel's slot, for at least frames more
    // updates from the next one, with the panel's factor 1.4, acceleration 7 and class floor. It
    // also grants off-road immunity (+0x148) and starts its own timer (+0x188, status +4
    // 0x04000000) for as long. Ignored in a cannon.
    void itemBoost(unsigned frames) {
        if (inCannon()) return;
        panelTicks = std::max(panelTicks, frames);
        immunityTicks = std::max(immunityTicks, frames);
        mushroomTicks = frames;
    }

    const DriverState& state() const { return current; }
    const Transform3& pose() const { return transform; }
    const std::array<WheelState, 4>& wheels() const { return hubs; }
    bool grounded() const { return contacts > 0; }
    float startCharge() const { return charge; }
    int driftDirection() const {
        if (!automatic) return sliding ? hopSide : 0;
        return autoDrifting ? (turn > 0 ? 1 : -1) : 0;
    }
    // The controls in effect (status +0x14 bit 4). On Retro Rewind automatic controls hand over
    // to manual for a drift press and come back after it.
    bool automaticDrift() const { return automatic; }

    // Out of bounds (PlayerSub18_activateOob, 0x80573B00): 130 updates of falling without
    // control, then the caller moves the kart to its respawn marker with relocate(). It lowers
    // 1.5 per update for 111 updates (0x80579A50) and is released on the last of them, with the
    // landing boost window (0x80581C90) open until it touches the ground.
    enum class Rescue : std::uint8_t { none, falling, lowering, landing };
    Rescue rescue() const { return rescueState; }
    // A KCL type 16 contact starts this from the step itself. A CPU's forced rescue calls it.
    void startFall();
    // Once per racing update before physics. True on the update that must relocate the kart.
    bool fallExpired();
    void relocate(Position3 position, float yawDegrees);
    const Trick& trick() const { return trickState; }

private:
    const CoursePhysics& course;
    KartGeometry geometry;
    DriverStats stats;
    RigidBody body;
    DriverState current;
    BodyContact chassis;
    BodyProbes probes{};
    bool continuedWall{};
    float cornerPush{};
    unsigned cornerFrames{};
    Position3 correction{};
    unsigned collisionCooldown{};
    float lateralGrip{.8f};
    Transform3 transform{};
    std::array<WheelState, 4> hubs{};
    Position3 smoothedUp{}, driveDirection{}, directionDelta{}, groundNormal{};
    unsigned contacts{}, age{}, airFrames{}, driftFrames{};
    // The current controls, and status +4 bit 28, an automatic drift in progress.
    bool automatic{}, autoDrifting{};
    enum class Brake { released, braking, waiting, reversing };
    Brake brake{};
    unsigned brakeFrames{}, boostTicks{}, stallTicks{}, standstillTicks{};
    bool started{}, spinning{}, standstillReady{};
    float stallScale{1};
    bool hopping{}, sliding{}, slipDrift{}, driftHeld{};
    unsigned hopFrames{}, turboCharge{}, superCharge{};
    int hopSide{};
    Position3 hopUp{}, hopForward{}, previousForward{};
    float hopVelocity{}, hopHeight{}, driftBonus{}, manualSlip{}, filteredTurn{};
    float handling{}, surfaceLimit{}, charge{}, pitch{}, speedLimit{}, turn{}, slip{};
    float nextHandling{}, previousStick{}, earlierStick{};
    float bank{}, bankLimit{}, bankStep{};
    float forkLean{}, forkLimit{}, nextYaw{};
    float lift{}, liftDecay{};
    unsigned wheelieTicks{}, wheelieLock{}, hardTurnTicks{};
    Rescue rescueState{};
    unsigned fallTicks{}, lowerCount{}, earlyWindow{}, lateWindow{};
    bool suspended{}, rescueArmed{}, acceleratePrevious{};
    float smoothedBack{};  // KartCollide+0x50, the trigger sphere's lean along the body axis
    // A jump pad (KCL type 8) until the next landing or other ground. Mushroom pads keep the
    // incoming direction, and the delayed one builds its vertical speed and allows steering.
    struct JumpPad {
        float minimum{}, maximum{}, vertical{};
        bool mushroom{}, delayed{}, steerable{};
    };
    JumpPad jump{};
    // This update's special surfaces over the body and wheel queries, ramp variant included.
    SurfaceFlags surfaces{};
    unsigned jumpVariant{}, panelTicks{}, rampTicks{}, immunityTicks{}, mushroomTicks{};
    bool ramp{}, immune{};
    // Trick state, the last floor contact's boost ramp variant (status +0x74) and trickable
    // ground. A trick landing boosts in slot 4 (zipperTicks).
    Trick trickState;
    int rampType{-1};
    bool trickableGround{};
    // KartMove+0xF4, the vertical stick's airborne pitch accumulator, and the update that
    // releases a lowered kart, which leaves it untouched.
    float dive{};
    bool releasing{};
    unsigned tireContacts{};  // status +4 bit 11 while nonzero
    void updateDive(float vertical);
    Trick::Air trickAir() const;
    bool directionHeld() const;
    // KartMove+0x254 bit 4: this update's direction step was skipped.
    bool directionSkipped{};
    const race::CannonCourse* cannons{};
    race::CannonFlight flight;
    int pendingCannon{-1}, cannonIndex{-1};
    bool afterCannon{};
    bool cannonBusy() const { return inCannon() || afterCannon; }
    void enterCannon();
    bool flyCannon();
    void carryCannon();
    // Status +4 bit 16: set by any wheel or body contact with type 22 (sticky road) or 11 (moving
    // water), even when other ground is deeper, and kept until a sticky probe misses.
    bool stickyRoad{};
    HalfPipe halfPipe;
    // KartBoost slot 4, which a trick or half-pipe landing starts, and the half-pipe's forced
    // accelerate window (status +8 bit 13).
    unsigned zipperTicks{}, zipperCount{};
    bool zipperDrive{};
    void landHalfPipe();
    // KartCollide+0x2c bit 11: the deepest floor of a contact this update had attribute 0x2000.
    bool trickableFloor{};
    // The same word's tire bits, which ignore the body (0x80571634 clears both first). A tire
    // sets 0x800 when its closest floor has 0x2000 or its faces include a boost ramp, and 0x1000
    // when the floor lacks 0x2000 or no face is a ramp. KartMove+0x254 bit 0x40 keeps 0x800 from
    // the previous update.
    bool tireRampFloor{}, tireOrdinaryFloor{}, previousRampFloor{};
    // KartPhysics+0x84, the moving road velocity eased toward the belts. body.conveyor is its copy at
    // dynamics +0xB0, which the sticky probe may flatten without changing this one.
    Position3 roadVelocity{};
    bool cpuControlled{};
    Transform3 forkPose() const;
    void place(Position3 position, Position3 rotationDegrees);
    void checkFallBoundary();
    void updateRespawnBoost(bool pressed);
    void updateSurfaces(bool landed);
    void startJump();
    bool holdsDirection() const { return (jump.maximum > 0 && !jump.steerable) || halfPipe.flying(); }
    // Status +4 bit 15, set from the 21st airborne update.
    bool longAir() const { return airFrames > 20; }
    // 0x8057A8B4 damps the stick on a steerable jump pad and in a long flight, also during the
    // countdown.
    float turnStick(float stick) const { return stick * (jump.steerable ? .35f : longAir() ? .01f : 1.f); }
    void updateBike(float stick, bool drifting);
    void updateWheelie(DriverInput input, float stick, float slope);
    void beginStep(DriverInput);
    void endStep();
    void collideKart(Driver&);
    void receiveBump(const Driver& source, const DriverStats& initiator, Position3 tangent, Position3 normal,
                     float sign);
    void updateDirection(bool landing, float previousSpeed, Position3 previousDrive);
    void updateStickyRoad(Position3& direction);
    void startEngine();
    void updateLaunch(DriverInput&);
    void updateDrift(DriverInput, float stick, bool driftPressed);
    void restoreAutomatic();
    const DriverStats::Steering& controls() const { return stats.controls(automatic); }
    float accelerate(DriverInput, bool drifting, bool boosting);
    void rebound(float speedLoss);
    void updateControls(DriverInput);
    void updateContacts(Position3 previousRight);
    Position3 bottomOut(const std::array<Suspension, 4>& casts, const std::array<Position3, 4>& arms);
    void updatePose();
};

}  // namespace native::course
