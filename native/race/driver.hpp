#pragma once

#include <algorithm>
#include <optional>
#include <string_view>
#include <vector>

#include "cannon.hpp"
#include "dynamics.hpp"
#include "half_pipe.hpp"
#include "item_effects.hpp"
#include "retro_handling.hpp"
#include "soft_wall.hpp"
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
// and 500cc (heavy). It keeps the boost panel's floor unscaled in Time Trials (timeTrial).
struct SpeedClass {
    constexpr SpeedClass(float performanceFactor = 1, float multiplier = 1, bool heavyClass = false,
                         bool timeTrialMode = false)
        : performance(performanceFactor), scale(multiplier), heavy(heavyClass), timeTrial(timeTrialMode) {}
    float performance, scale;
    bool heavy, timeTrial;
};

// Retro Rewind's race-wide handling options: the course pack's ultra mini-turbos (ConfigRT.pul
// byte 0x46) and the Race setting Brake Drift (0x63000 set to 1).
struct RetroHandling {
    bool ultraMiniTurbo{}, brakeDrift{};
};

// KartCollide+0x4A (0x80571634): how many updates in a row, up to 3, the first fall sensor
// sphere touched a solid fall face (KCL type 10). A wall in that sphere only holds back the fall.
class SolidFallCount {
public:
    // One update's first sphere. True when it starts a fall: it touches the face without a wall
    // after three updates in a row did.
    bool update(bool solidFall, bool wall) {
        const bool falls = count == 3 && solidFall && !wall;
        count = solidFall ? std::min(count + 1, 3u) : 0;
        return falls;
    }
    void clear() { count = 0; }

private:
    unsigned count{};
};

// transmission is Retro Rewind's two-bit handling mode (803D2BB8): 0 keeps each vehicle's own
// drift type, 1 makes every vehicle drift inside, 2 only bikes and 3 makes bikes drift outside.
// automatic is the selected control mode, the one every reset starts from.
struct DriverStats {
    DriverStats(std::span<const std::uint8_t> kartTable, std::span<const std::uint8_t> driverTable, unsigned vehicle,
                unsigned driver, SpeedClass speedClass, unsigned transmission = 0, bool automatic = true,
                bool retro = false, RetroHandling options = {});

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
    // The engine factor, and the boost panel and mushroom slot's raw floor (808B5CB0): 115, scaled
    // by the class only outside Time Trials and when that scale exceeds 1 (803D0934).
    float performance{1}, panelFloor{115};
    // The Star and Mega or Thunder Cloud raw speed floors and Bullet Bill's hard speed limit, times
    // the class scale (1, or Retro Rewind's class multiplier times the course's STGI factor;
    // 803D0934 rewrites 0x808B5CAC, 0x808B5CBC and 0x808B59F8).
    float starFloor{105}, megaFloor{95}, bulletSpeed{145};
    float topSpeed{}, maxLift{}, turnSpeed{}, tilt{}, response{};
    float driftResponse{}, driftDecay{};
    std::array<Steering, 2> steering{};
    std::array<float, 4> acceleration{};
    std::array<float, 3> knots{};
    std::array<float, 2> driftAcceleration{};
    float driftKnot{};
    unsigned driftType{}, miniTurbo{};
    std::array<float, 32> surfaceSpeed{}, surfaceHandling{};
    // Retro Rewind only: ultra mini-turbos (803D2CF4), offline whenever the pack enables them,
    // brake drift (803C8F00), always in 200cc and 500cc and by the setting outside Time Trials, and
    // the fast fall of 200cc and 500cc (803C8D88).
    bool ultraMiniTurbo{}, brakeDrift{}, fastFall{};
};

// How a relocated kart comes down: step lower per update, held for held updates and released
// on the next. A revived battle kart takes its own values (battle::reviveLowering).
struct RespawnLowering {
    float step{1.5f};
    unsigned held{110};
};

class Driver {
public:
    // Every course query of this driver's update is scoped to its racer index (registration order).
    Driver(const CoursePhysics&, const KartGeometry&, const DriverStats&, Position3 grid, Position3 rotationDegrees,
           unsigned racer = ObjectPresence::unscoped);
    void reset(Position3 grid, Position3 rotationDegrees);
    const DriverState& advance(DriverInput input);
    // When contacts is given, it receives every bump a kart took this update, by index into
    // drivers and in the order they resolved.
    static void advanceAll(std::span<Driver* const> drivers, std::span<const DriverInput> inputs,
                           std::vector<race::KartContact>* contacts = nullptr);
    // Enable cannon triggers. The course must outlive the driver.
    void useCannons(const race::CannonCourse& course) { cannons = &course; }
    // Enable the course's water currents (KMP AREA type 3). The course must outlive the driver.
    void useWater(const WaterCourse& course) { currents = course.empty() ? nullptr : &course; }
    const WaterCurrent& water() const { return waterCurrent; }
    // Enable the course's fall areas (KMP AREA type 10), which Retro Rewind filters by the lap
    // progress of setProgress. The route must outlive the driver.
    void useFallAreas(const race::CourseRoute& route, bool retro);
    // The checkpoint and last key checkpoint (race::LapTracker) as the lap update before this
    // driver update left them.
    void setProgress(std::uint16_t checkpoint, std::uint8_t key) { progress = {checkpoint, key}; }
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
    // The other item effects for the next update (race::RaceItems::drive): the status speed
    // factor and boost slot, off-road immunity, the damage reaction's speed factor, push and
    // control lock, a bullet's route target and a crush's press of the body spheres and wheels.
    // Ignored in a cannon. A placement or relocation drops the press it holds. The first step of
    // an accepted reaction resets the motion here, after this update's motion as in 0x805675DC.
    void setItems(const race::ItemDrive& drive);

    const DriverState& state() const { return current; }
    const Transform3& pose() const { return transform; }
    // KartGeometry::radius (0x805B883C) before scale.
    float radius() const { return geometry.radius; }
    // KartMove+0x38, the smoothed up this update steered and moved with (not the drawn pose's up).
    Position3 smoothedUpAxis() const { return smoothedUp; }
    const std::array<WheelState, 4>& wheels() const { return hubs; }
    // Where the next update's body queries sweep from, by sphere.
    const BodyProbes& bodySweeps() const { return probes; }
    bool grounded() const { return contacts > 0; }
    float startCharge() const { return charge; }
    int driftDirection() const {
        if (!automatic) return sliding ? hopSide : 0;
        return autoDrifting ? (turn > 0 ? 1 : -1) : 0;
    }
    // The controls in effect (status +0x14 bit 4). On Retro Rewind automatic controls hand over
    // to manual for a drift press and come back after it.
    bool automaticDrift() const { return automatic; }
    // Status +8 bit 21: the sea check found the lowest tire under the course's water level.
    bool wet() const { return inSea; }

    // Out of bounds (PlayerSub18_activateOob, 0x80573B00): 130 updates of falling without
    // control, then the caller moves the kart to its respawn marker with relocate(). It lowers
    // 1.5 per update for 111 updates (0x80579A50) and is released on the last of them, with the
    // landing boost window (0x80581C90) open until it touches the ground.
    enum class Rescue : std::uint8_t { none, falling, lowering, landing };
    Rescue rescue() const { return rescueState; }
    // A KCL type 16 contact starts this from the step itself. A CPU's forced rescue calls it.
    void startFall();
    // Battle modes (RaceConfig +0xB70 3, 9 or 10) fall 60 updates longer, 190 (0x80573E68).
    void useBattleFalls() { fallUpdates = 190; }
    // Once per racing update before physics. A kart below y = 0 starts falling here. True on the
    // update that must relocate the kart.
    bool fallExpired();
    using Lowering = RespawnLowering;
    void relocate(Position3 position, float yawDegrees, Lowering lowering = {});
    // A battle kart that vanished after its elimination: no update moves it and no kart touches
    // it until relocate() brings it back.
    void freeze() { frozen = true; }
    bool isFrozen() const { return frozen; }
    // A ghosted battle kart (eliminated or reviving) passes through the other karts.
    void setGhost(bool ghosted) { ghost = ghosted; }
    bool ghosted() const { return ghost; }
    const Trick& trick() const { return trickState; }

private:
    CourseQuery course;
    KartGeometry geometry;
    DriverStats stats;
    RigidBody body;
    DriverState current;
    BodyContact chassis;
    BodyProbes probes{};
    bool continuedWall{};
    float cornerPush{};
    unsigned cornerFrames{};
    SoftWall softWall;
    // KartCollide +0x68, the highest body corner strength, which only the kart's creation resets.
    float cornerPeak{};
    Position3 correction{};
    unsigned collisionCooldown{};
    float lateralGrip{.8f};
    Transform3 transform{};
    std::array<WheelState, 4> hubs{};
    Position3 smoothedUp{}, driveDirection{}, directionDelta{}, groundNormal{};
    // KartMove+0xA0, the steering correction after a landing, and the drive direction that this
    // update's landing kept (+0x50, while +0x98 is set). See easeLandingTurn.
    float landingTurn{};
    std::optional<Position3> landingDirection;
    void updateLandingTurn();
    unsigned contacts{}, age{}, airFrames{}, driftFrames{};
    // The fast fall's controls: this update's vertical stick before any control lock, and status
    // +0x96, a drift press on the last grounded update. wheelGravity is the gravity the wheel
    // collision reads (PAL 808B658C, Retro Rewind 803C9484).
    float rawVertical{}, wheelGravity{-1.3f};
    bool fallDelayed{};
    void updateFastFall();
    // The current controls, and status +4 bit 28, an automatic drift in progress.
    bool automatic{}, autoDrifting{};
    enum class Brake { released, braking, waiting, reversing };
    Brake brake{};
    unsigned brakeFrames{}, boostTicks{}, stallTicks{}, standstillTicks{};
    bool started{}, spinning{}, standstillReady{};
    float stallScale{1};
    bool hopping{}, sliding{}, slipDrift{}, driftHeld{};
    unsigned hopFrames{}, turboCharge{}, superCharge{};
    // Retro Rewind's per-racer ultra mark (80439BFC), set by a release at ultra.
    bool ultraBoost{};
    TurboRules turboRules() const;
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
    unsigned fallUpdates{130}, fallTicks{}, lowerCount{}, earlyWindow{}, lateWindow{};
    Lowering lowering{};
    bool frozen{}, ghost{};
    bool suspended{}, rescueArmed{}, acceleratePrevious{};
    float smoothedBack{};  // KartCollide+0x50, the trigger sphere's lean along the body axis
    SolidFallCount solidFalls;
    // The fall areas, empty when the course has none, and KartCollide+0x6C, the last one accepted.
    std::span<const race::CourseArea> fallAreas;
    bool retroFallAreas{};
    int fallArea{-1};
    struct Progress {
        std::uint16_t checkpoint{};
        std::uint8_t key{};
    } progress;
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
    race::ItemDrive items{};
    bool riding{};  // the last drive given had a bullet
    void beginAction();
    void startBullet();
    void resetMotion();
    void endDrift();
    // Status +8 bit 0 (a KartAction), +4 bit 4 (falling) and +0xC bit 27 (a bullet), among other
    // states, refuse panels, boost ramps, trick and half-pipe landing boosts and a mini-turbo
    // (0x8057F1D0, 0x8057F630, 0x8057F7A8, 0x8057F96C, 0x80582F9C).
    bool boostsRefused() const { return items.action.locked || items.bullet || rescueState == Rescue::falling; }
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
    const WaterCourse* currents{};
    WaterCurrent waterCurrent;
    bool correcting{};  // a CPU route correction this update
    void updateWaterArea();
    void updateWater(const FloorContacts&);
    // The lowest active tire bottom of the last wheel pass, kept only on a course with a water
    // level object. A placement or a cannon flight, which run no wheel pass, clear it.
    std::optional<float> lowestTire;
    bool inSea{};
    void checkSea();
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
    void checkFallBoundary(Position3 previousPosition, bool againstWall);
    void checkFallArea();
    void updateRespawnBoost(bool pressed);
    void updateSurfaces(bool landed);
    float surfaceFactor() const;
    float panelFloor() const;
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
    // Bit 0: the other kart took a bump from this one. Bit 1: this one took a bump from it.
    unsigned collideKart(Driver&);
    // False when the collision cooldown turns the bump away.
    bool receiveBump(const Driver& source, const DriverStats& initiator, Position3 tangent, Position3 normal,
                     float sign);
    void updateDirection(bool landing, float previousSpeed, Position3 previousDrive, bool previousRamp);
    void updateStickyRoad(Position3& direction);
    void startEngine();
    void updateLaunch(DriverInput&);
    void updateDrift(DriverInput, float stick, bool driftPressed);
    void restoreAutomatic();
    const DriverStats::Steering& controls() const { return stats.controls(automatic); }
    float accelerate(DriverInput, bool drifting, bool boosting);
    float speedFloor(float slotFloor, float surface) const;
    void rebound(float speedLoss);
    void updateControls(DriverInput);
    void updateContacts(Position3 previousRight);
    void updateSoftWall(const std::array<Suspension, 4>& casts);
    Position3 bottomOut(const std::array<Suspension, 4>& casts, const std::array<Position3, 4>& arms);
    // Without a body floor, the normalized sum of the bottomed wheels' normals that 0x805B78D0
    // writes into the body record as its floor, for the contact pass that follows.
    std::optional<Position3> bottomFloor;
    void updatePose();
};

}  // namespace native::course
