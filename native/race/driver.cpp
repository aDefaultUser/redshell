#include "driver.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <utility>

#include "contact_grip.hpp"
#include "landing_turn.hpp"
#include "physics_math.hpp"
#include "yaw_gate.hpp"

namespace native::course {
using namespace math;
namespace {
constexpr float epsilon = std::numeric_limits<float>::epsilon();
constexpr std::uint32_t stickyTypes = 1u << 22 | 1u << 11;  // sticky road and moving water
constexpr std::uint16_t trickableAttribute = 0x2000;
constexpr std::uint32_t halfPipeType = 1u << 19;
constexpr std::uint32_t beltType = 1u << 21;

Position3 cross(Position3 a, Position3 b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

Position3 normalized(Position3 v) {
    const float length = dot(v, v);
    return length > epsilon ? v * (1 / root(length)) : v;
}

Position3 onPlane(Position3 vector, Position3 normal) { return normalized(cross(cross(normal, vector), normal)); }

// Both sticky road helpers (0x805AE9EC, 0x805AEBD0) sum the projection from the last component.
float alongNormal(Position3 v, Position3 normal) { return normal[2] * v[2] + normal[0] * v[0] + normal[1] * v[1]; }

// VEC3_perpInPlane with normalization. A vector along the normal has no direction in the plane.
Position3 stickyPlane(Position3 v, Position3 normal) {
    return std::abs(alongNormal(v, normal)) == 1 ? Position3{} : onPlane(v, normal);
}

// RKGeom::rejUnit: remove the component along a unit normal.
Position3 rejection(Position3 v, Position3 normal) {
    const float along = alongNormal(v, normal);
    return {v[0] - normal[0] * along, v[1] - normal[1] * along, v[2] - normal[2] * along};
}

Position3 mapVector(const Transform3& basis, Position3 v) {
    return {dot({basis[0], basis[1], basis[2]}, v), dot({basis[4], basis[5], basis[6]}, v),
            dot({basis[8], basis[9], basis[10]}, v)};
}

std::array<float, 2> sinCosDegrees(float degrees) {
    return sinCosIndex(degrees * (std::numbers::pi_v<float> / 180) * (128.f / std::numbers::pi_v<float>));
}

Orientation gridRotation(Position3 degrees) {
    const auto [sx, cx] = sinCosDegrees(.5f * degrees[0]);
    const auto [sy, cy] = sinCosDegrees(.5f * degrees[1]);
    const auto [sz, cz] = sinCosDegrees(.5f * degrees[2]);
    return Orientation{0, 0, sz, cz} * Orientation{0, sy, 0, cy} * Orientation{sx, 0, 0, cx};
}

Transform3 compose(const Transform3& a, const Transform3& b) {
    Transform3 result{};
    for (unsigned row = 0; row < 12; row += 4) {
        for (unsigned j = 0; j < 4; ++j) {
            float value = a[row] * b[j];
            value = std::fma(a[row + 1], b[4 + j], value);
            value = std::fma(a[row + 2], b[8 + j], value);
            result[row + j] = j == 3 ? value + a[row + 3] : value;
        }
    }
    return result;
}

Transform3 angleTransform(Position3 angles, Position3 origin = {}) {
    const auto [sx, cx] = sinCosDegrees(angles[0]);
    const auto [sy, cy] = sinCosDegrees(angles[1]);
    const auto [sz, cz] = sinCosDegrees(angles[2]);
    return {cy * cz,
            sx * sy * cz - cx * sz,
            cx * cz * sy + sx * sz,
            origin[0],
            cy * sz,
            cx * cz + sx * sy * sz,
            cx * sz * sy - sx * cz,
            origin[1],
            -sy,
            sx * cy,
            cx * cy,
            origin[2]};
}

// EGG::Vector3f::normalise2: scale by the reciprocal root, leave short vectors as they are.
Position3 unit(Position3 v) {
    const float length = dot(v, v);
    return length > epsilon ? v * inverseRoot(length) : v;
}

// EGG::Quatf::makeVectorRotation: the shortest arc taking unit vector from onto to.
Orientation vectorRotation(Position3 from, Position3 to) {
    const float scale = root(std::max(0.f, 2 * (1 + dot(from, to))));
    if (scale <= epsilon) return {};
    const auto axis = cross(from, to) * (1 / scale);
    return {axis[0], axis[1], axis[2], .5f * scale};
}

// Quaternion product a * b in the AI's operation order (0x8059C798).
Orientation product(Orientation a, Orientation b) {
    const Position3 u{a.x, a.y, a.z}, v{b.x, b.y, b.z};
    const auto axis = (cross(u, v) + v * a.w) + u * b.w;
    return {axis[0], axis[1], axis[2], a.w * b.w - dot(u, v)};
}

// CPU heading step (0x80731044, 0x80731204): move direction a fraction rate toward the
// target flattened onto the up plane and turn the body rotation by the same arc.
Orientation aimRotation(Orientation rotation, Position3 direction, Position3 up, Position3 toTarget, float rate) {
    const float upLength = squared(up);
    if (!(upLength > 0)) return rotation;
    const auto flat = unit(toTarget - up * (dot(toTarget, up) / upLength));
    const auto from = unit(direction);
    // A target at the kart or straight above it gives no heading to aim at.
    if (dot(flat, flat) <= epsilon || dot(from, from) <= epsilon) return rotation;
    const auto to = unit(from + (flat - from) * rate);
    if (!(dot(to, to) > epsilon)) return rotation;
    auto result = product(vectorRotation(from, to), rotation);
    result.normalize();
    return result;
}

race::Vec3 vector(Position3 p) { return {p[0], p[1], p[2]}; }
Position3 point(race::Vec3 v) { return {v.x, v.y, v.z}; }

// Cannon heading step (0x805855BC): turn the body front a fraction toward aim, then
// slerp the same fraction toward the rotation that also brings its up axis to up.
Orientation cannonTurn(Orientation rotation, Position3 aim, Position3 up) {
    constexpr float rate = .3f;
    const auto front = rotation.rotate({0, 0, 1});
    const auto turned = unit(front + (unit(aim) - front) * rate);
    auto result = product(vectorRotation(unit(front), turned), rotation);
    result.normalize();
    auto rolled = product(vectorRotation(result.rotate({0, 1, 0}), up), result);
    rolled = slerp(result, rolled, rate);
    rolled.normalize();
    return rolled;
}

// A turn of the body rotation about the up vector, world up if that is degenerate (0x80731148).
Orientation axisTurn(Orientation rotation, Position3 up, float radians) {
    if (squared(up) <= epsilon) up = {0, 1, 0};
    const auto [s, c] = sinCosIndex(.5f * radians * 40.7436637878418f);
    auto result = product({up[0] * s, up[1] * s, up[2] * s, c}, rotation);
    result.normalize();
    return result;
}

struct Launch {
    float maxCharge;
    unsigned duration;
};
constexpr Launch launches[] = {{.85f, 0}, {.88f, 10}, {.905f, 20}, {.925f, 30}, {.94f, 45}, {.95f, 70}};

BytesView parameterRow(BytesView data, unsigned index) {
    constexpr unsigned length = 396;
    if (data.size() < 4 || (data.size() - 4) % length || word(data, 0) != (data.size() - 4) / length ||
        index >= word(data, 0))
        throw std::invalid_argument("Invalid kart or driver parameter table");
    return data.subspan(4 + std::size_t(index) * length, length);
}

template <std::size_t N>
float sample(float ratio, const std::array<float, N>& values, const std::array<float, N - 1>& knots) {
    float lower = 0;
    for (unsigned i = 0; i + 1 < N; ++i) {
        if (ratio < knots[i]) {
            const float slope = (values[i + 1] - values[i]) / (knots[i] - lower);
            return values[i] + slope * (ratio - lower);
        }
        lower = knots[i];
    }
    return values.back();
}

// KartMove+0x2C, which a bullet sets to 145 times the class scale (0x805858AC, 0x808B59F8).
float hardSpeedLimit(const DriverStats& stats, bool bullet) {
    return bullet ? stats.bulletSpeed : stats.hardSpeedLimit;
}
}  // namespace

std::string_view vehicleBsp(unsigned vehicleId) {
    static constexpr std::string_view paths[] = {
        "bsp/sdf_kart.bsp", "bsp/mdf_kart.bsp", "bsp/ldf_kart.bsp", "bsp/sa_kart.bsp",  "bsp/ma_kart.bsp",
        "bsp/la_kart.bsp",  "bsp/sb_kart.bsp",  "bsp/mb_kart.bsp",  "bsp/lb_kart.bsp",  "bsp/sc_kart.bsp",
        "bsp/mc_kart.bsp",  "bsp/lc_kart.bsp",  "bsp/sd_kart.bsp",  "bsp/md_kart.bsp",  "bsp/ld_kart.bsp",
        "bsp/se_kart.bsp",  "bsp/me_kart.bsp",  "bsp/le_kart.bsp",  "bsp/sdf_bike.bsp", "bsp/mdf_bike.bsp",
        "bsp/ldf_bike.bsp", "bsp/sa_bike.bsp",  "bsp/ma_bike.bsp",  "bsp/la_bike.bsp",  "bsp/sb_bike.bsp",
        "bsp/mb_bike.bsp",  "bsp/lb_bike.bsp",  "bsp/sc_bike.bsp",  "bsp/mc_bike.bsp",  "bsp/lc_bike.bsp",
        "bsp/sd_bike.bsp",  "bsp/md_bike.bsp",  "bsp/ld_bike.bsp",  "bsp/se_bike.bsp",  "bsp/me_bike.bsp",
        "bsp/le_bike.bsp",
    };
    if (vehicleId >= std::size(paths)) throw std::out_of_range("Vehicle ID");
    return paths[vehicleId];
}

Position3 respawnPosition(Position3 marker, Position3 rotationDegrees, unsigned slot, bool solo) {
    if (slot >= 12) throw std::out_of_range("Invalid respawn slot");
    Position3 position = marker;
    if (!solo) {
        constexpr float lanes[] = {-1, 1, -3, 3};
        const auto rotation = gridRotation(rotationDegrees);
        const auto side = rotation.rotate({-1, 0, 0}) * (150 * lanes[slot % 4]);
        const auto back = rotation.rotate({0, 0, -1}) * (300.f * float(slot / 4));
        position = position + (side + back);
    }
    position[1] += 700;
    return position;
}

DriverStats::DriverStats(BytesView kartTable, BytesView driverTable, unsigned vehicle, unsigned driver,
                         SpeedClass speedClass, unsigned transmission, bool autoTransmission, bool retroRules,
                         RetroHandling options)
    : automatic(autoTransmission),
      retro(retroRules),
      ultraMiniTurbo(retroRules && options.ultraMiniTurbo),
      brakeDrift(retroRules && brakeDriftAllowed(speedClass.heavy, options.brakeDrift, speedClass.timeTrial)),
      fastFall(retroRules && speedClass.heavy) {
    const auto kart = parameterRow(kartTable, vehicle);
    if (driver >= 24) driver = driver < 41 ? 23 + (driver - 23) / 6 : 23;
    const auto bonus = parameterRow(driverTable, driver);
    const auto parameter = [&](unsigned offset) {
        const float value = scalar(kart, offset) + scalar(bonus, offset);
        if (!std::isfinite(value)) throw std::invalid_argument("Non-finite vehicle statistic");
        return value;
    };
    const auto load = [&](unsigned offset, auto& values) {
        for (float& value : values) {
            value = parameter(offset);
            offset += 4;
        }
    };
    const float scale = speedClass.scale;
    weightClass = word(kart, 8);
    mass = speedClass.heavy ? 6 : parameter(0x10);
    bumpTorque = scalar(kart, 0x14);
    // Retro Rewind changes the combined statistics when the racer is created: 803D28D0 for mode
    // 1, 803D2978 for 2 and 803D29B4 for 3. Inside drift has no outside limit, and only a kart
    // made to drift inside charges its mini-turbo 20 ticks longer.
    driftType = word(kart, 4);
    float outsideLimit = parameter(0x64);
    miniTurbo = word(kart, 0x6c) + word(bonus, 0x6c);
    const bool kartType = driftType == 0;
    if (transmission == 1 || (transmission == 2 && !kartType)) {
        if (kartType)
            miniTurbo += 20;
        else
            outsideLimit = 0;
        driftType = 2;
    } else if (transmission == 3 && !kartType) {
        driftType = 1;
        outsideLimit = 45;
    }
    topSpeed = (parameter(0x18) * scale) * speedClass.performance;
    hardSpeedLimit = 120 * scale;
    boostAcceleration = 3 * scale;
    performance = speedClass.performance;
    panelFloor = rawPanelFloor(scale, speedClass.timeTrial);
    starFloor = 105 * scale;
    megaFloor = 95 * scale;
    bulletSpeed = 145 * scale;
    if (scale > 1) driftThreshold = .55f * (1 / scale);
    maxLift = scalar(kart, 0x180);
    turnSpeed = parameter(0x1c);
    tilt = scalar(kart, 0x20);
    load(0x24, acceleration);
    for (float& value : acceleration) value *= scale;
    load(0x34, knots);
    load(0x40, driftAcceleration);
    driftKnot = parameter(0x48);
    response = parameter(0x54);
    driftResponse = parameter(0x60);
    // The automatic drift halves the outside limit.
    steering[0] = {parameter(0x4c), parameter(0x58), outsideLimit};
    steering[1] = {parameter(0x50), parameter(0x5c), outsideLimit * .5f};
    driftDecay = parameter(0x68);
    load(0x70, surfaceSpeed);
    load(0xf0, surfaceHandling);
    if (!(topSpeed > 0) || !(maxLift > 0) || !(mass > 0)) throw std::invalid_argument("Invalid kart settings");
}

Driver::Driver(const CoursePhysics& map, const KartGeometry& kart, const DriverStats& controls, Position3 grid,
               Position3 rotationDegrees, unsigned racer)
    : course(map, racer), geometry(kart), stats(controls), body(kart) {
    reset(grid, rotationDegrees);
}

void Driver::reset(Position3 grid, Position3 rotationDegrees) {
    place(course.physics().spawnPosition(grid, geometry.clearance), rotationDegrees);
    waterCurrent.reset();
    started = false;
    stallScale = 1;
    rescueState = Rescue::none;
    fallTicks = lowerCount = earlyWindow = lateWindow = 0;
    lowering = {};
    frozen = ghost = false;
    rescueArmed = acceleratePrevious = false;
    smoothedBack = 0;
    solidFalls.clear();
    fallArea = -1;
    cornerPeak = 0;
}

void Driver::place(Position3 position, Position3 rotationDegrees) {
    body = RigidBody(geometry);
    body.position = position;
    body.orientation = body.rotation = gridRotation(rotationDegrees);
    suspended = false;
    continuedWall = false;
    cornerPush = 0;
    cornerFrames = 0;
    softWall = {};
    correction = {};
    collisionCooldown = 0;
    lateralGrip = .8f;
    current = {};
    current.hasHandlebarYaw = geometry.bike;
    chassis = {};
    // The kart stands at full height and its body sweeps start from the new pose.
    items.pressY = items.travelScale = 1;
    probes = body.centers(geometry);
    updatePose();
    current.direction = driveDirection = current.forward;
    current.travelDirection = driveDirection * -1.f;
    smoothedUp = body.up;
    directionDelta = groundNormal = {};
    landingTurn = 0;
    landingDirection.reset();
    charge = pitch = turn = slip = 0;
    contacts = age = airFrames = driftFrames = 0;
    // The grid and every relocation start from the selected controls.
    automatic = stats.automatic;
    autoDrifting = false;
    brake = Brake::released;
    brakeFrames = boostTicks = stallTicks = standstillTicks = 0;
    spinning = standstillReady = false;
    hopping = sliding = slipDrift = driftHeld = false;
    hopFrames = turboCharge = superCharge = 0;
    ultraBoost = false;
    hopSide = 0;
    hopUp = hopForward = previousForward = {};
    hopVelocity = hopHeight = driftBonus = manualSlip = filteredTurn = 0;
    speedLimit = stats.topSpeed;
    handling = nextHandling = surfaceLimit = 1;
    previousStick = earlierStick = 0;
    bank = 0;
    bankLimit = .6f;
    bankStep = .08f;
    forkLean = forkLimit = nextYaw = 0;
    lift = liftDecay = 0;
    wheelieTicks = wheelieLock = hardTurnTicks = 0;
    jump = {};
    surfaces = {};
    jumpVariant = panelTicks = rampTicks = immunityTicks = mushroomTicks = 0;
    ramp = immune = false;
    halfPipe.reset();
    zipperTicks = zipperCount = 0;
    zipperDrive = false;
    trickState = Trick(geometry.bike);
    rampType = -1;
    trickableGround = false;
    dive = 0;
    releasing = false;
    tireContacts = 0;
    flight = {};
    pendingCannon = cannonIndex = -1;
    afterCannon = false;
    stickyRoad = trickableFloor = false;
    roadVelocity = {};
    tireRampFloor = tireOrdinaryFloor = previousRampFloor = directionSkipped = false;
    lowestTire.reset();
    inSea = false;
    // A respawn keeps the water area and segment but loses the current's velocity.
    waterCurrent.clearVelocity();
    for (unsigned i = 0; i < hubs.size(); ++i) hubs[i].reset(geometry.wheels[i], transform);
}

void Driver::startFall() {
    // Ignored while the earlier fall still counts down (status +4 bit 4), while the relocated kart
    // is lowered, and by a cannon, which carries the kart over boundaries and away from the CPU
    // route checks.
    if (rescueState == Rescue::falling || rescueState == Rescue::lowering || inCannon()) return;
    rescueState = Rescue::falling;
    fallTicks = fallUpdates;
    rescueArmed = false;
    earlyWindow = lateWindow = 0;
}

bool Driver::fallExpired() {
    // PlayerSub18_updateRespawn (0x80573ED4) first starts a fall for a kart that ended the last
    // update below y = 0 (0x80573F04), and the same update then counts it, so the kart moves to
    // its marker 130 updates (190 in a battle) after the first one that ended below zero.
    if (body.position[1] < 0) startFall();
    if (rescueState != Rescue::falling || !fallTicks) return false;
    return --fallTicks == 0;
}

void Driver::relocate(Position3 position, float yawDegrees, Lowering descent) {
    // The kart keeps only the marker's yaw. The launch has already happened.
    place(position, {0, yawDegrees, 0});
    rescueState = Rescue::lowering;
    lowerCount = 0;
    lowering = descent;
    frozen = false;
    solidFalls.clear();
}

void Driver::checkFallBoundary(Position3 previousPosition, bool againstWall) {
    // KartCollide 0x80571634 runs after the body's collision push and before the wheel
    // corrections and the pose update, so the pose still holds the last update's up vector and
    // position. It queries two spheres, and each call (0x805718D4) first smooths the body's forward
    // lean against the smoothed up vector. The first sphere, radius 100 and mask 0xE0F8BDFF, stays
    // in place and counts solid fall faces. The second, radius 80 and mask 0x05070000, sweeps from
    // the last position and finds the type 16 fall boundary (0x80571D98) and type 18.
    const auto forward = body.rotation.rotate({0, 0, 1});
    const float lean = dot(forward, smoothedUp);
    const auto base = body.position + current.up * (.3f * -geometry.clearance);
    const auto sensor = [&] {
        smoothedBack += .3f * (lean - smoothedBack);
        return base + forward * (1.8f * (smoothedBack * -geometry.halfLength));
    };
    constexpr float stationary = std::numeric_limits<float>::infinity();
    const auto first = course.sphere(sensor(), {stationary, stationary, stationary}, 100, 0xe0f8bdffu);
    if (solidFalls.update(first.types & (1u << 10), first.types & CoursePhysics::wallMask)) startFall();
    const auto hit = course.sphere(sensor(), previousPosition, 80, 0x05070000u);
    current.routeTrigger = hit.types & (1u << 18);
    if (hit.types & (1u << 16)) startFall();
    // Then a kart that met a wall on the last update, unless it is a bullet, tests a third sphere
    // of its own radius (KartCollide+0x14), stationary at the pushed body position. Only a
    // variant 7 face as its deepest type 16 starts the fall (0x80571D98 with its third argument
    // set).
    if (againstWall && !items.bullet) {
        const auto face = course.sphere(body.position, {stationary, stationary, stationary}, geometry.radius, 1u << 16)
                              .fallBoundary;
        if (face && face.variant() == 7) startFall();
    }
    checkFallArea();
}

void Driver::useFallAreas(const race::CourseRoute& route, bool retro) {
    const bool any = std::ranges::any_of(route.areas, [](const race::CourseArea& area) { return area.type == 10; });
    fallAreas = any ? std::span(route.areas) : std::span<const race::CourseArea>{};
    retroFallAreas = retro;
}

// The same update ends with the course map's fall areas at the body's position (0x80516808),
// keeping the last accepted area while it still holds the kart. An area Retro Rewind rejects
// (803CBB60) leaves that one as it was.
void Driver::checkFallArea() {
    if (fallAreas.empty()) return;
    const auto& at = body.position;
    const int found = race::areaAt(fallAreas, {at[0], at[1], at[2]}, 10, fallArea);
    if (found < 0) return;
    if (retroFallAreas && !race::fallAreaApplies(fallAreas[std::size_t(found)], progress.checkpoint, progress.key))
        return;
    fallArea = found;
    startFall();
}

void Driver::updateRespawnBoost(bool pressed) {
    // 0x80581C90: a fresh accelerate press within four updates before or after touchdown
    // boosts for 30 updates in slot 0. The first press after release uses up the early chance.
    constexpr unsigned window = 4, duration = 30;
    if (rescueState == Rescue::landing) {
        if (contacts) {
            if (earlyWindow)
                boostTicks = std::max(boostTicks, duration);
            else
                lateWindow = window;
            rescueState = Rescue::none;
            rescueArmed = false;
        }
        if (earlyWindow) --earlyWindow;
        if (rescueArmed && pressed) {
            earlyWindow = window;
            rescueArmed = false;
        }
    } else if (lateWindow) {
        if (pressed) {
            boostTicks = std::max(boostTicks, duration);
            lateWindow = 0;
        } else {
            --lateWindow;
        }
    }
}

void Driver::updatePose() {
    transform = body.orientation.transform(body.position);
    current.position = body.position;
    current.forward = {transform[2], transform[6], transform[10]};
    current.up = {transform[1], transform[5], transform[9]};
    current.velocity = body.velocity;
}

Trick::Air Driver::trickAir() const {
    return {airFrames, rampType, contacts > 0, ramp, surfaces.ramp, items.action.locked};
}

bool Driver::directionHeld() const { return airFrames > 5 || holdsDirection() || trickState.holdsDirection(trickAir()); }

void Driver::updateDirection(bool landing, float previousSpeed, Position3 previousDrive, bool previousRamp) {
    body.stabilization = .1f;
    // 0x8057D398: a landing after three or more airborne updates sets both up vectors to the
    // ground normal and skips the contact smoothing and its descent stabilization. A hop above
    // its start height (status +4 bit 19) only sets its stabilization, from a per vehicle type
    // table (0x808B5A18 + 16 * type, word 1): .5 for karts and outside drift bikes, .22 for
    // inside drift bikes.
    if (landing) {
        body.up = smoothedUp = groundNormal;
    } else if (hopping && hopHeight > 0) {
        body.stabilization = geometry.bike && stats.driftType == 2 ? .22f : .5f;
    } else if (contacts) {
        // Leaving a crest of trickable or ramp ground, the up vector (KartMove+0x44) keeps its
        // old value for this update, and the smoothing follows it. The speed and drive direction
        // are those from before this update's jump pad.
        const bool crest = (previousRampFloor || trickState.trickableTimer() > 0) &&
                           dot(groundNormal, previousDrive) > 0 && previousSpeed > 50 && tireOrdinaryFloor;
        const auto normal = crest ? body.up : groundNormal;
        body.up = normal;
        // A mushroom raises the boost flag (+4 0x100000) when used, so its first update counts.
        // The boost ramp flag (+4 bit 31) is read before this update's ramp timer refresh, so
        // it counts from the update after the first ramp contact through the one that clears it.
        // Half-pipe ground (+8 0x200) skips every fixed response flag (0x8057D630).
        const bool fixedResponse =
            !halfPipe.touched() && (current.boosting || mushroomTicks || current.wheelie || previousRamp);
        const float response = fixedResponse
                                   ? .8f
                                   : std::clamp(.8f - 6 * std::abs(dot(normal, current.forward)), .3f, .8f);
        smoothedUp = normalized(smoothedUp + (normal - smoothedUp) * response);
        const float descent = -dot(current.forward, smoothedUp);
        if (descent > .1f) body.stabilization += std::min(.2f, .5f * descent);
        // A boost ramp under a wheel at the last update's floor queries replaces it with .4
        // (0x8057D7D4). Neither a body-only ramp contact nor the 60-update ramp boost counts.
        if (surfaces.wheelRamp) body.stabilization = .4f;
    }
    previousRampFloor = tireRampFloor;

    if (airFrames > 20 && !halfPipe.flying()) {
        // 0x8057D888: a long flight eases both up vectors toward world up, snapping above .99.
        const auto level = [](Position3 v) {
            return v[1] > .99f ? Position3{0, 1, 0} : normalized(v + (Position3{0, 1, 0} - v) * .03f);
        };
        smoothedUp = level(smoothedUp);
        body.up = level(body.up);
    }
    const auto right = body.rotation.rotate({1, 0, 0});
    const auto forward = normalized(cross(right, smoothedUp));
    const auto [s, c] = sinCosDegrees((slip + manualSlip) * .5f);
    const auto lean = body.up * -s;
    // Only the automatic drift update sets this lean (0x8057E300), so manual controls keep the
    // last one. That is none for a racer that never drove automatic.
    if (automatic) body.extra = Orientation{lean[0], lean[1], lean[2], c};
    // The steering target alone also turns by the landing correction (0x8057A318).
    const auto [turnSine, turnCosine] = sinCosDegrees((slip + (manualSlip + landingTurn)) * .5f);
    const auto axis = smoothedUp * turnSine;
    const Orientation turnRotation{axis[0], axis[1], axis[2], turnCosine};
    const auto target = onPlane(mapVector(turnRotation.transform({}), hopping ? hopForward : forward), smoothedUp);
    current.direction = onPlane(forward, body.up);
    // A jump pad skips steering and the ground projection (0x8057A140) unless it allows steering,
    // and so does a trick.
    directionSkipped = directionHeld();
    if (directionSkipped) return;
    const auto delta = target - driveDirection;
    const auto before = cross(driveDirection, target);
    if (dot(delta, delta) > epsilon) {
        directionDelta = directionDelta + delta * handling;
        driveDirection = normalized(driveDirection + directionDelta);
        directionDelta = directionDelta * .1f;
    }
    if (dot(delta, delta) <= epsilon || dot(before, cross(driveDirection, target)) < 0) {
        driveDirection = target;
        directionDelta = {};
    }
}

// The end of the direction update (0x8057A724) runs even when the step was skipped, and after a
// trick start has lifted the drive direction.
void Driver::updateLandingTurn() {
    landingTurn = easeLandingTurn(landingTurn, driveDirection, landingDirection, smoothedUp);
}

// 0x80583B88, between the direction step and the off-road check. On a sticky road, moving water
// or a 0x2000 floor above speed 20, look for type 22 or 11 ahead along this update's motion,
// halving the step and dropping 200 along the pose's up axis after each miss, and follow the
// face found: the drive direction moves into its plane, and the moving road and moving water
// velocities lose their component along its normal. Three misses clear the sticky state.
void Driver::updateStickyRoad(Position3& direction) {
    constexpr float radius = 200;
    constexpr float absent = std::numeric_limits<float>::infinity();
    // A half-pipe flight (status +8 bit 10) clears the state and skips the probe.
    if (halfPipe.flying()) stickyRoad = false;
    if (halfPipe.flying() || !(stickyRoad || trickableFloor) || !(std::abs(current.speed) > 20)) return;
    auto position = body.position;
    auto step = body.conveyor + direction * current.speed;
    const auto down = Position3{transform[1], transform[5], transform[9]} * -radius;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto hit = course.sphere(position + step, {absent, absent, absent}, radius, 0x00400800u);
        if (hit.types) {
            direction = stickyPlane(direction, hit.floorNormal);
            body.conveyor = rejection(body.conveyor, hit.floorNormal);
            body.water = rejection(body.water, hit.floorNormal);
            return;
        }
        step = step * .5f;
        position = position + down;
    }
    stickyRoad = false;
}

void Driver::rebound(float speedLoss) {
    const auto normal = chassis.wallNormal;
    const auto hit = normal * std::min(speedLoss, 60.f);
    auto along = current.forward * dot(current.forward, hit);
    const auto across = (hit - along) * .9f;
    if (dot(current.forward, normal) > 0) along = {};
    const auto impulse = along * .3f + across * .9f;
    body.force = body.force + impulse;
    if (contacts) {
        const auto pivot = body.position + chassis.arm - current.up * (.5f * -dot(current.up, chassis.arm));
        const auto twist =
            cross(body.orientation.inverseRotate(pivot - body.position), body.orientation.inverseRotate(impulse));
        body.torque = body.torque + twist * stats.bumpTorque;
    }
}

void Driver::startEngine() {
    for (const auto& level : launches) {
        if (charge <= level.maxCharge) {
            boostTicks = level.duration;
            return;
        }
    }
    stallTicks = 120;
}

void Driver::updateLaunch(DriverInput& input) {
    if (!started) {
        started = true;
        if (input.cpu) {
            // CPUs never charge: the launch was drawn at race setup (0x8073EE8C).
            const int launch = input.cpu->startBoost;
            if (launch < -1 || launch > 5) throw std::invalid_argument("CPU start boost");
            if (launch < 0)
                stallTicks = 120;
            else
                boostTicks = launches[launch].duration;
        } else if (input.accelerate) {
            startEngine();
        }
    }
    body.lean = {};
    if (stallTicks) {
        const auto elapsed = 120 - stallTicks;
        if (elapsed) {
            input.accelerate = input.brake = input.drift = false;
            input.steering = input.vertical = 0;
        }
        if (elapsed > 30) stallScale *= .97f;
        const auto phase = std::uint16_t((elapsed + 1) * 800);
        const float angle = (float(std::numbers::pi / 180) * (40 * sinCosIndex(phase / 256.f)[0])) * stallScale;
        const auto [s, c] = sinCosIndex(.5f * angle * float(128 / std::numbers::pi));
        body.lean = {0, s, 0, c};
    }
    spinning = !boostTicks && !panelTicks && !zipperTicks && !ramp && input.accelerate && input.brake &&
               std::abs(current.speed) < 10;
    if (spinning) {
        if (standstillTicks == 75)
            standstillReady = true;
        else
            ++standstillTicks;
    } else {
        if (standstillReady && input.accelerate && !input.brake) boostTicks = 30;
        standstillTicks = 0;
        standstillReady = false;
    }
}

float Driver::accelerate(DriverInput input, bool drifting, bool boosting) {
    if ((!drifting || automatic) && (!continuedWall || std::abs(body.tractionSpeed) >= 3))
        current.speed += body.tractionSpeed;
    if (current.speed < -20) current.speed += .5f;
    float acceleration = 0;
    if (!contacts || spinning) {
        if (ramp && airFrames < 4)
            acceleration = 7;
        else if (jump.maximum > 0 && !input.accelerate && !boosting && !ramp)
            current.speed *= .99f;
        else if (airFrames > 5 || halfPipe.flying())
            current.speed *= .999f;
    } else if (boosting) {
        // The later slot wins. Panels (slot 2) keep 7 in every class, and slot 4, a trick or
        // half-pipe landing, 6; the slot 0 boost scales with it. A Star, Mega, cloud or bullet
        // is no slot, and a real boost's acceleration wins over theirs.
        constexpr std::array<float, 6> slotAcceleration{0, 5, 7, 10, 6, 3};
        acceleration = current.boostSlot ? slotAcceleration[current.boostSlot] : stats.boostAcceleration;
    } else if (ramp || jump.maximum > 0) {
        acceleration = 7;
    } else {
        if (input.accelerate && items.powered()) {
            // A Star, Mega or cloud accelerates by 3 whatever the speed or drift (0x8057AB68).
            acceleration = 3;
        } else if (input.accelerate) {
            const float ratio = speedLimit > 0 ? current.speed / speedLimit : 1;
            acceleration = ratio < 0  ? 1
                           : drifting ? sample(ratio, stats.driftAcceleration, std::array{stats.driftKnot})
                                      : sample(ratio, stats.acceleration, stats.knots);
        } else if (input.brake) {
            switch (brake) {
                case Brake::braking:
                    acceleration = -1.5f;
                    break;
                case Brake::waiting:
                    if (++brakeFrames > 15) brake = Brake::reversing;
                    break;
                case Brake::reversing:
                    acceleration = -2;
                    break;
                case Brake::released:
                    break;
            }
        } else {
            current.speed *= current.speed > 0 ? .98f : .95f;
        }
        if (!automatic && !drifting)
            current.speed *=
                stats.turnSpeed + (1 - stats.turnSpeed) * (1 - std::abs(filteredTurn) * current.speedRatio);
    }
    // Retro Rewind's brake drift. The drift button has already made its controls manual.
    if (stats.brakeDrift && brakeDrifting({.dedicated = input.brakeDrift,
                                           .accelerate = input.accelerate,
                                           .brake = input.brake,
                                           .drift = input.drift,
                                           .manual = !automatic,
                                           .grounded = contacts > 0,
                                           .boosting = boosting,
                                           .ramp = ramp}))
        acceleration = -1.5f;
    const float previous = current.speed;
    if (acceleration < 0) acceleration = std::max(acceleration, std::min(0.f, -20 - current.speed));
    current.speed += acceleration;
    if (stallTicks > 1) current.speed = 0;
    if (spinning) current.speed *= .8f;
    if (brake == Brake::braking && current.speed < 0) {
        brake = Brake::waiting;
        brakeFrames = 0;
        current.speed = 0;
    }
    return previous;
}

// The minimum soft speed limit (0x8057B9BC) from the active boost slot's raw floor (KartMove+0x128;
// only the panel and mushroom slot has one), or zero for none. A Star raises it to 105 and Mega or a
// cloud to 95 (class scaled); the larger raw floor is then scaled once by the shrink, the engine
// factor and the surface. The shrink does not apply on a boost ramp or on half-pipe ground or flight
// (status +4 bit 31, +8 bits 9 and 10; +8 bit 12 is not ported).
float Driver::speedFloor(float slotFloor, float surface) const {
    const float status = items.star ? stats.starFloor : items.mega || items.cloud ? stats.megaFloor : 0;
    const float raw = std::max(slotFloor, status);
    return raw > 0 ? effectiveFloor(raw, items.topFactor, stats.performance, surface,
                                    ramp || halfPipe.touched() || halfPipe.flying())
                   : 0;
}

// Retro Rewind's two hooks in the manual update (803A0320 ending a drift, 803A0354 on the ground
// without a hop or drift) return a racer that selected automatic controls to them.
void Driver::restoreAutomatic() {
    if (stats.retro && stats.automatic) automatic = true;
}

// The mini-turbo rules for this chassis and drift type (retro_handling.hpp).
TurboRules Driver::turboRules() const { return {stats.retro, geometry.bike, stats.ultraMiniTurbo, stats.driftType}; }

void Driver::updateDrift(DriverInput input, float stick, bool driftPressed) {
    const auto& manual = stats.controls(false);
    const int side = (stick < 0) - (stick > 0);
    if (hopping) {
        hopFrames = std::min(3u, hopFrames + 1);
        if (!hopSide) hopSide = side;
    } else if (!contacts && !sliding && side) {
        if (!input.drift)
            slipDrift = false;
        else if (!hopSide) {
            hopSide = side;
            slipDrift = true;
            // Entering the drift in the air clears a manual bike's wheelie state as a hop does below.
            if (geometry.bike && !automatic) {
                current.wheelie = false;
                liftDecay = 0;
            }
        }
    }
    if (contacts && ((hopping && hopFrames >= 3) || slipDrift)) {
        if (hopping && stats.driftType != 2) {
            const auto forward = body.rotation.rotate({0, 0, 1});
            const auto flat = normalized(forward - hopUp * dot(hopUp, forward));
            manualSlip = std::clamp(manualSlip - hopSide * separationAngle(hopForward, flat), -60.f, 60.f);
        }
        hopping = slipDrift = false;
        sliding = input.drift && hopSide && current.speed >= stats.driftThreshold * stats.topSpeed;
        if (sliding) driftBonus = .5f * (current.speedRatio * manual.driftRate);
    } else if (contacts && driftPressed) {
        hopping = true;
        // A hop (0x8057DA5C) cancels a bike's wheelie through 0x80588B30, which with manual
        // controls calls 0x805883C4 whether or not a wheelie is active: the flag and lift decay
        // are cleared and no cooldown starts.
        if (geometry.bike && !automatic) {
            current.wheelie = false;
            liftDecay = 0;
        }
        hopFrames = 0;
        hopSide = 0;
        hopUp = body.rotation.rotate({0, 1, 0});
        hopForward = body.rotation.rotate({0, 0, 1});
        hopVelocity = body.external[1] = 10;
        hopHeight = body.force[1] = 0;
    }
    // 0x8057DC44: in a flight that skipped this update's direction step (KartMove+0x254 bit 4,
    // also during a trick), a drift follows the body's yaw by the angle from the previous forward
    // axis, flattened onto the current up axis, to the current one. Inside drift bikes keep their
    // angle. A half-pipe flight (+8 0x400) skips this and keeps the stored axis.
    if (!halfPipe.flying()) {
        const auto forward = body.rotation.rotate({0, 0, 1});
        if (!contacts && (sliding || slipDrift) && stats.driftType != 2 && directionSkipped) {
            const auto up = body.rotation.rotate({0, 1, 0});
            const auto flat = previousForward - up * dot(previousForward, up);
            if (dot(flat, flat) > epsilon) {
                const auto from = normalized(flat);
                const float angle = separationAngle(from, forward);
                manualSlip += cross(from, forward)[1] > 0 ? -angle : angle;
            }
        }
        previousForward = forward;
    }
    if (sliding) {
        const bool fast = current.speed > stats.driftThreshold * stats.topSpeed;
        if (!input.drift || !input.accelerate || !fast) {
            if (!input.brake && fast && turboCharge > 270 && !boostsRefused())
                boostTicks = std::max(
                    boostTicks, releaseDuration(turboStage(turboRules(), turboCharge, superCharge), stats.miniTurbo,
                                                ultraBoost));
            sliding = false;
            hopSide = 0;
            turboCharge = superCharge = 0;
            restoreAutomatic();
        } else if (airFrames <= 5) {
            if (stats.driftType != 2) {
                float angle = -hopSide * manualSlip;
                if (angle > manual.driftLimit)
                    angle = std::max(manual.driftLimit, angle - 2);
                else
                    angle = std::min(manual.driftLimit, angle + 150 * manual.driftRate);
                manualSlip = -hopSide * angle;
            }
            chargeTurbo(turboRules(), turboCharge, superCharge, stick * hopSide < -.4f ? 5 : 2);
        }
    } else if (contacts && !hopping && !slipDrift) {
        hopSide = 0;
        manualSlip = std::copysign(std::max(0.f, std::abs(manualSlip) - stats.driftDecay), manualSlip);
        restoreAutomatic();
    }
}

void Driver::updateControls(DriverInput input) {
    const float previousSpeed = current.speed;
    const auto previousDrive = driveDirection;
    const bool landed = contacts && airFrames > 0;
    // Landing and air time also count during the countdown, where a wheelie can lift a bike.
    const bool landing = contacts && airFrames >= 3;
    const bool previousRamp = ramp;
    landingDirection.reset();
    if (landing) {
        const auto flat = onPlane(driveDirection, groundNormal);
        directionDelta = flat * dot(flat, flat);
        landingDirection = flat;
    }
    airFrames = contacts ? 0 : airFrames + 1;
    current.airStart = airFrames == 1;
    // The contact pass ends a trick on landing (0x80594BD4) and, unless the kart is falling,
    // extends boost slot 4 to the landing duration (0x8057F7A8).
    const auto trickLanding = trickState.contact(contacts > 0, trickableGround);
    if (trickLanding.settle) body.stuntDecay = body.stuntDecay * *trickLanding.settle;
    if (trickLanding.boost && !boostsRefused()) zipperTicks = std::max(zipperTicks, trickLanding.boost);
    halfPipe.update(course, {body, smoothedUp, driveDirection, geometry.clearance, hopHeight, airFrames});
    updateFastFall();
    if (!input.racing) {
        if (!airFrames) fallDelayed = false;
        current.boosting = false;
        updateDirection(landing, previousSpeed, previousDrive, previousRamp);
        updateLandingTurn();
        current.travelDirection = driveDirection * -1.f;
        handling = nextHandling;
        // CPUs charge too (0x8059487C), but launch at their drawn level.
        if (input.accelerate)
            charge = std::min(1.f, charge + (.02f - (.02f - .002f) * charge));
        else
            charge *= .96f;
        // The charge still builds in the air, but the pitch is dropped as while racing.
        pitch = contacts ? -.015f * charge : 0;
        // The turn filter runs through the countdown, and a bike also leans and lifts.
        const float stick = std::clamp(input.steering, -1.f, 1.f);
        filteredTurn = turn =
            std::clamp(-turnStick(stick) * stats.response + filteredTurn * (1 - stats.response), -1.f, 1.f);
        if (geometry.bike) {
            body.steering[0] = pitch;
            const auto projected = airFrames > 5 ? driveDirection : onPlane(driveDirection, smoothedUp);
            updateWheelie(input, stick, projected[1]);
            updateBike(stick, false);
            body.external = body.external - smoothedUp * dot(smoothedUp, body.external);
        } else {
            body.angular[0] += pitch;
            body.external[0] = body.external[2] = 0;
        }
        checkSea();
        // The stick is not read before the race starts (0x8059487C).
        updateDive(0);
        body.drive = {};
        return;
    }
    updateSurfaces(landed);
    updateLaunch(input);
    if (input.trick > 4) throw std::invalid_argument("Trick direction");
    // 0x805763E4 follows the jump pad update and precedes the automatic drift.
    if (const auto spin = trickState.update(input.trick, trickAir())) body.stunt = body.stunt * *spin;
    current.tricking = trickState.started();
    const float raw = std::clamp(input.steering, -1.f, 1.f);
    const float stick = input.wheel ? (raw * 4 + previousStick * 2 + earlierStick) / 7 : raw;
    earlierStick = previousStick;
    previousStick = raw;
    // The hop takes a fresh press (status +4 bit 7), whatever the controls were before it.
    const bool driftPressed = input.drift && !driftHeld;
    driftHeld = input.drift;
    if (!airFrames) fallDelayed = driftPressed;
    if (stats.retro) {
        // Retro Rewind keeps the drift button flags for automatic controls (80594A60) and then
        // switches to manual while drift is pressed or held (803A03B0).
        if (input.drift) automatic = autoDrifting = false;
        // It also starts each automatic drift update from no angle (803A0388).
        slip = 0;
    }
    // Automatic drift (0x8057E0DC) runs before the turn filter (0x8057A8B4). While active it
    // takes the drift side from the stick on the ground, which the filter then blends in. Manual
    // controls skip it and keep its count.
    if (automatic) {
        if (!current.wheelie && std::abs(stick) > .85f && current.speed >= stats.driftThreshold * stats.topSpeed)
            driftFrames = std::min(driftFrames + 1, 12u);
        else
            driftFrames = 0;
        autoDrifting = driftFrames == 12;
    }
    if (autoDrifting) {
        const auto& automaticControls = stats.controls(true);
        if (stats.driftType == 2) slip = 0;
        if (contacts) {
            hopSide = stick < 0 ? 1 : -1;
            slip -= hopSide * (30 * automaticControls.driftRate);
        }
        slip = std::clamp(slip, -automaticControls.driftLimit, automaticControls.driftLimit);
    } else {
        if (automatic) hopSide = 0;
        slip = std::copysign(std::max(0.f, std::abs(slip) - stats.driftDecay), slip);
    }
    const bool steeringDrift = sliding || autoDrifting;
    const auto response = steeringDrift ? stats.driftResponse : stats.response;
    const float targetTurn = hopping && hopSide ? float(hopSide) : -turnStick(stick);
    filteredTurn = std::clamp(targetTurn * response + filteredTurn * (1 - response), -1.f, 1.f);
    // Players lean the drift turn toward the drift side; CPUs do not.
    const float bias = input.cpu ? 0.f : .2f;
    turn = steeringDrift ? std::clamp(.5f * (filteredTurn + hopSide) * (1 - bias) + bias * hopSide, -1.f, 1.f)
                         : filteredTurn;

    // The hop height advances before the stabilization reads it in updateDirection.
    if (!automatic) {
        hopVelocity = .998f * hopVelocity + body.gravity;
        hopHeight += hopVelocity;
        if (hopHeight < 0) hopHeight = hopVelocity = 0;
    }
    updateDirection(landing, previousSpeed, previousDrive, previousRamp);
    // KartMove+0x74, the drive direction that the sticky road may move into its own plane.
    auto projected = directionHeld() ? driveDirection : onPlane(driveDirection, smoothedUp);
    // 0x80575D7C requests a start after the direction update. Off a jump pad (status +4 bit 30)
    // the lift turns the drive direction (KartMove+0x5C) and replaces the projected one (+0x74).
    if (trickState.tryStart(current.speedRatio, rampType)) {
        const auto lifted = jump.maximum > 0 ? std::nullopt
                                             : Trick::lift(driveDirection, projected, smoothedUp, stats.weightClass,
                                                           trickState.trickMode());
        if (lifted) projected = driveDirection = *lifted;
        current.tricking = true;
        // A bike's start cancels its wheelie through the KartMove vtable (slot at +0x70).
        if (geometry.bike) {
            current.wheelie = false;
            liftDecay = 0;
        }
    }
    updateLandingTurn();
    handling = nextHandling;
    updateStickyRoad(projected);
    checkSea();
    // Retro Rewind (803A02CC) also runs the manual update for automatic karts, and for automatic
    // outside drift bikes outside an automatic drift.
    const bool manualUpdate =
        !automatic || (stats.retro && (stats.driftType == 0 || (stats.driftType == 1 && !autoDrifting)));
    if (manualUpdate) updateDrift(input, stick, driftPressed);
    const bool drifting = autoDrifting || sliding;
    if (geometry.bike) updateWheelie(input, stick, projected[1]);
    // The highest active KartBoost type sets the factor, acceleration and floor: 0 mini-turbo,
    // 2 panel or mushroom, 4 trick or half-pipe landing. Types 1, 3 and 5 never start.
    const bool boosting = boostTicks > 0 || panelTicks > 0 || zipperTicks > 0;
    current.boosting = boosting;
    current.boostSlot = zipperTicks ? 4u : panelTicks ? 2u : 0u;
    // 803D2F58: the ultra mark lasts until an update without any boost.
    if (!boosting) ultraBoost = false;
    if (zipperDrive) {
        // After a half-pipe landing the kart accelerates by itself for 50 updates, not counting
        // a later flight, and does not yaw while the count is below 10.
        input.accelerate = true;
        if (!halfPipe.flying() && ++zipperCount >= 50) {
            zipperCount = 0;
            zipperDrive = false;
        }
        if (zipperCount < 10) body.angular[1] = 0;
    }
    // 0x8057B9BC: a bullet sets its speed to its hard limit times the engine factor, skipping
    // the acceleration, the boost slots and the speed floors.
    const float previous = items.bullet ? std::exchange(current.speed, stats.bulletSpeed * stats.performance)
                                        : accelerate(input, drifting, boosting);
    // 0x8057BC54: out of bounds the speed decays by 0.95 per update.
    if (rescueState == Rescue::falling) current.speed *= .95f;
    current.speed *= items.action.speedScale;
    current.travelDirection = driveDirection * (current.speed > 0 ? 1.f : -1.f);
    // A CPU's rubber band cap (KartMove+0x1c) stands in for the kart's base speed here only,
    // and only on the ground (status +4 bit 18, 0x8057B9BC). A bullet drives at base speed.
    const float topSpeed =
        (input.cpu && input.cpu->speedCap && contacts && !items.bullet ? *input.cpu->speedCap : stats.topSpeed) *
        items.topFactor;
    // The later boost slot wins and a wheelie adds to it: a boosting wheelie is capped at
    // top * (1.2f + .15f), as observed on the Mario Circuit staff bike (106.258499). The panel
    // also raises the limit to its floor, a ramp to 100, and a jump pad replaces top speed.
    // A slot 4 landing boost has no floor and overrides the panel's. Speed factors per KartBoost
    // type from 0x808B5C90 onward.
    constexpr std::array<float, 6> slotFactor{1.2f, 1.25f, 1.4f, 1.7f, 1.3f, 1.25f};
    const unsigned slot = current.boostSlot;
    const float boostFactor = slot ? slotFactor[slot] : miniTurboFactor(ultraBoost, stats.driftType);
    const float factor = (boosting ? boostFactor : 1.f) + (current.wheelie ? .15f : 0.f);
    const float surface = surfaceFactor();
    float target = topSpeed * (factor * surface);
    if (jump.maximum > 0)
        target = jump.maximum * (jump.mushroom ? 1.f : factor * surface);
    else if (const float floor = speedFloor(boosting && slot == 2 ? stats.panelFloor : 0, surface); floor > 0)
        target = std::max(target, floor);
    if (ramp) target = std::max(target, 100.f);
    if (items.bullet) target = current.speed;
    if (boostTicks) --boostTicks;
    if (panelTicks) --panelTicks;
    if (zipperTicks) --zipperTicks;
    // The mushroom flag clears before the pitch on the last update of the boost slot.
    if (mushroomTicks) --mushroomTicks;
    if (stallTicks) --stallTicks;
    const bool newImpact = chassis.wall && !continuedWall;
    continuedWall = chassis.wall;
    float retention = 1;
    if (chassis.wall) {
        auto wall = chassis.wallNormal;
        if (wall[1] > 0) {
            wall[1] = 0;
            wall = normalized(wall);
        }
        const float approach = dot(current.travelDirection, wall);
        if (approach < 0) retention = std::max(0.f, 1 + approach);
        speedLimit = target * (approach < 0 ? retention * .4f : 1);
    } else {
        speedLimit = std::max(target, speedLimit - 3);
    }
    // 0x8057BFD4: the soft limit (+0x18) is capped by the hard one before the speed is.
    speedLimit = std::min(speedLimit, hardSpeedLimit(stats, items.bullet));
    current.speed = std::clamp(current.speed, -speedLimit, speedLimit);
    if (jump.maximum > 0) current.speed = std::max(current.speed, jump.minimum);
    const bool bounce = newImpact && retention < .9f && previous - current.speed > 30;
    if (newImpact && retention < .9f && previous - current.speed > 15)
        current.wallImpact = (body.position - chassis.wallNormal) - body.position;
    if (newImpact) {
        current.direction = driveDirection = current.forward;
        manualSlip = 0;
    }
    if (bounce) rebound(previous - current.speed);
    const bool backwards = current.speed < 0;
    current.speedRatio = std::min(std::abs(current.speed / stats.topSpeed), 1.f);
    if (!input.accelerate && !boosting && contacts && std::abs(current.speed) < 30 && smoothedUp[1] > 0 &&
        smoothedUp[1] < 1)
        current.speed += 2 * (1 - smoothedUp[1]) * std::clamp(-current.forward[1], -.5f, .5f);
    const float speed = current.speed;
    if (!contacts || drifting || (!input.brake && speed >= 0))
        brake = Brake::released;
    else if (input.brake && brake == Brake::released)
        brake = speed > 5 ? Brake::braking : Brake::reversing;
    const bool reversing = input.brake && speed <= 0;
    float rate = drifting ? controls().driftRate : controls().handling;
    if (sliding && stats.driftType != 2) {
        driftBonus *= .99f;
        rate += driftBonus;
    }
    float yaw = turn * rate;
    if (hopping && hopHeight > 0) yaw *= 1.4f;
    if (!drifting) {
        if (!(hopping && hopHeight > 0) && !chassis.wall && std::abs(speed) < 1)
            yaw = 0;
        else if (reversing)
            yaw = -yaw;
        else if (speed < 20)
            yaw = yaw * .4f + (speed / 20) * (yaw * (1 - .4f));
        else if (speed < 70)
            yaw = yaw * .5f + (1 - (speed - 20) / 50) * (yaw * .5f);
        else
            yaw *= .5f;
    }
    if (automatic && std::abs(stick) > .3f)
        yaw += ((std::abs(stick) - .3f) / .7f) * ((yaw * (drifting ? .2f : .5f)) * current.speedRatio);
    if (!items.action.locked)
        yaw = gateYaw(yaw, {.grounded = contacts > 0,
                            .rampWindow = ramp && trickState.rampWindowOpen(),
                            .steerablePad = jump.steerable,
                            .airtime = airFrames,
                            .degrees = gateDegrees(body, driveDirection)});
    body.steering[1] = current.wheelie ? yaw * .2f : yaw;
    // 0x8057D1D4: the mushroom flag raises the response from .08 to .25, halved in a wheelie.
    float targetPitch = std::clamp(previous - speed, -3.f, 3.f) * .15f * (mushroomTicks ? .25f : .08f);
    if (mushroomTicks && current.wheelie) targetPitch *= .5f;
    if (!contacts)
        pitch = 0;
    else if (spinning)
        pitch = -.015f * (float(standstillTicks) / 75);
    else if (ramp || jump.maximum > 0)
        // 0x8057D1D4 levels the pitch at once while a boost ramp or jump pad (status +4 bits
        // 31 and 30) is active, including the launch update itself.
        pitch = 0;
    else if (bounce)
        pitch = targetPitch * (geometry.bike ? 3.f : 10.f);
    else
        pitch += (targetPitch - pitch) * (stats.driftType ? .2f : 1.f);
    if (geometry.bike) {
        body.steering[0] += pitch;
        updateBike(stick, drifting);
    } else {
        body.angular[0] += pitch;
        // 0x8057CF0C rolls into the lateral motion only with a tire on the ground, which a body
        // contact is not. Otherwise it damps the roll, except during a hop above its start height.
        if (tireContacts) {
            const auto heading = onPlane(current.forward, body.up);
            const auto across = current.velocity - heading * dot(heading, current.velocity);
            const auto lateral = cross(cross(body.up, across), body.up);
            const float length = dot(lateral, lateral);
            if (length > epsilon) {
                const float sign = cross(heading, lateral)[1] > 0 ? -1.f : 1.f;
                const float roll = sign * std::min(1.f, root(length));
                body.angular[2] += roll * stats.tilt * std::abs(filteredTurn);
            }
        } else if (!(hopping && hopHeight > 0)) {
            body.angular[2] *= .98f;
        }
    }
    updateDive(std::clamp(input.vertical, -1.f, 1.f));

    const auto forward = newImpact ? driveDirection : projected;
    // Half-angle samples for 0.5 degrees on the road, 4 on a boost ramp and 0.2 in the air
    // (0x8057B9BC). Jump pads keep this pitch and its vertical drive.
    const bool onRamp = surfaces.ramp;
    const float sine = onRamp ? .0348964185f : contacts ? .00436284440f : .00174513762f;
    const float cosine = onRamp ? .999317706f : contacts ? .999946475f : .999978602f;
    const auto axis = cross(smoothedUp, driveDirection) * ((backwards ? -1.f : 1.f) * sine);
    const Orientation slope{axis[0], axis[1], axis[2], cosine};
    body.drive = mapVector(slope.transform({}), forward) * speed;
    // A half-pipe flight caps the climb at 65 (the zipper's 0x808917B8), as recorded on every
    // flight update.
    body.drive[1] = std::min(body.drive[1], halfPipe.flying() ? 65.f : 90.f);
}

float Driver::surfaceFactor() const { return items.ignoreSurface ? 1.f : surfaceLimit; }

// The panel and mushroom floor as 0x8057B9BC applies it.
float Driver::panelFloor() const {
    return effectiveFloor(stats.panelFloor, items.topFactor, stats.performance, surfaceFactor(),
                          ramp || halfPipe.touched() || halfPipe.flying());
}

// Retro Rewind's fast fall (retro_handling.hpp), after this update's air count and half-pipe step.
void Driver::updateFastFall() {
    if (!stats.fastFall) return;
    const auto gravity = fastFallGravity(airFrames, fallDelayed, rawVertical, halfPipe.flying());
    body.gravity = gravity.dynamics;
    wheelGravity = gravity.wheels;
}

// 0x805869DC, after the vehicle's own rotation. The accumulator decays on every update. In the
// air the vertical stick, scaled in over the first 50 airborne updates, adds to it, and a centered
// stick after that eases it toward a slight nose drop. It turns the body about its X axis. From
// 50 airborne updates on, tilting the body away from the up vector by more than 20 degrees also
// scales this update's gravity by up to 0.2, down with the nose up and up with it level or down.
void Driver::updateDive(float vertical) {
    dive *= .96f;
    if (contacts || releasing) return;
    // A sideways bike stunt (trick category 6) pushes the nose down.
    if (trickState.started() && trickState.rotationState().category == 6) vertical = std::min(vertical + .4f, 1.f);
    if (airFrames <= 50)
        vertical *= float(airFrames) / 50.f;
    else if (std::abs(vertical) < .1f)
        dive += .05f * (-.025f - dive);
    dive = std::clamp(dive + vertical * .005f, -.8f, .8f);
    body.steering = body.steering + Position3{dive, 0, 0};
    if (airFrames < 50) return;
    const float tilt = (separationAngle(body.up, body.rotation.rotate({0, 1, 0})) - 20) / 20;
    if (!(tilt > 0)) return;
    const float scale = .2f * std::min(tilt, 1.f);
    body.gravity *= body.rotation.rotate({0, 0, 1})[1] > 0 ? 1 - scale : 1 + scale;
}

// Boost panels (type 6) refresh boost slot 2 and boost ramps (type 7) a separate timer on
// every grounded update, and both suspend the off-road slowdown. A jump pad (type 8) holds
// until the next landing or other ground. Landing on a pad starts its own entry at once, after
// the previous pad's end and delayed impulse (0x80582530, then 0x8057FD18).
void Driver::updateSurfaces(bool landed) {
    if (surfaces.panel && !boostsRefused()) {
        // A mushroom's longer remaining time in the same slot is kept.
        panelTicks = std::max(panelTicks, 60u);
        immunityTicks = std::max(immunityTicks, 60u);
    }
    if (surfaces.ramp && !boostsRefused()) {
        rampTicks = 60;
        immunityTicks = std::max(immunityTicks, 60u);
    }
    // Unlike a boost slot, the ramp is no longer active on the update its timer reaches zero.
    if (rampTicks) --rampTicks;
    ramp = rampTicks > 0;
    immune = immunityTicks > 0;
    if (immunityTicks) --immunityTicks;
    // 0x8057C3D4: immunity keeps the road's speed and handling until the next contact replaces them.
    if (immune) {
        surfaceLimit = 1;
        nextHandling = stats.surfaceHandling[0];
    }
    if (landed || (contacts && !surfaces.jumpPad)) jump = {};
    if (jump.delayed) {
        // Add 20 until the sum passes the impulse, then cap it. The pad's own entry adds
        // nothing, so this starts on the update after it.
        body.external[1] += 20;
        if (body.external[1] > jump.vertical) {
            body.external[1] = jump.vertical;
            jump.delayed = false;
        }
    }
    if (surfaces.jumpPad && !jump.maximum) startJump();
}

// 0x8058677C closes 0x8057C3D4, after the sticky road and before the manual drift. A tire more than
// 260 below the level starts the fall at once, and any depth slows the kart toward the vehicle's
// type 3 surface speed, fully at 100 deep, in place of the speed factor the ground left.
void Driver::checkSea() {
    inSea = false;
    const auto level = course.physics().seaLevel();
    if (!level || !lowestTire) return;
    const auto contact = seaContact(*level, *lowestTire, immune || items.surfaceProof, stats.surfaceSpeed[3]);
    if (contact.falls) startFall();
    inSea = contact.wet;
    if (contact.speedFactor) surfaceLimit = *contact.speedFactor;
}

void Driver::startJump() {
    // Minimum and maximum speed and vertical impulse at 808B5BD0. Retro Rewind's variant 7 is
    // stronger.
    static constexpr JumpPad pads[]{{50, 50, 35}, {50, 50, 47}, {59, 59, 30}, {73, 73, 45, true},
                                    {73, 73, 53, true, true, true}, {56, 56, 50}, {55, 55, 35}, {56, 56, 50}};
    if (jumpVariant >= std::size(pads)) return;
    jump = jumpVariant == 7 && stats.retro ? JumpPad{85, 85, 75} : pads[jumpVariant];
    // The mushrooms switch to 808B5C38 after a boost above 1.3 or a floor above 110 times the
    // engine factor. The panel's 1.4 and its effective floor qualify, and so does an ultra marked
    // mini-turbo's 1.32.
    const float multiplier = zipperTicks  ? 1.3f
                             : panelTicks ? 1.4f
                             : boostTicks ? miniTurboFactor(ultraBoost, stats.driftType)
                                          : 1.f;
    const float floor = panelTicks && !zipperTicks ? panelFloor() : 0;
    if (jump.mushroom && (multiplier > 1.3f || floor > 110 * stats.performance)) {
        jump.minimum = jump.maximum = 100;
        jump.vertical = jumpVariant == 3 ? 70 : 65;
    }
    if (!jump.mushroom) {
        // Ordinary pads level the drive direction and keep only its horizontal speed.
        const auto level = normalized({driveDirection[0], 0, driveDirection[2]});
        current.speed *= dot(driveDirection, level);
        driveDirection = level;
    }
    current.speed = std::max(current.speed, jump.minimum);
    // Like a hop, an immediate launch also drops the vertical force that the springs left for
    // this update (dynamics +0x114 at 0x8057FD18).
    if (!jump.delayed) {
        body.external[1] = jump.vertical;
        body.force[1] = 0;
    }
}

void Driver::updateWheelie(DriverInput input, float stick, float slope) {
    // 0x80588798 reads the same direction as a trick, never a held control.
    const bool raise = input.trick == 1;
    const bool lower = input.trick == 2;
    if (!wheelieLock) {
        if (!current.wheelie && raise && contacts && !hopping && !driftDirection() && !spinning) {
            current.wheelie = true;
            hardTurnTicks = wheelieTicks = 0;
            liftDecay = 0;
            wheelieLock = 20;
        } else if (current.wheelie && lower) {
            current.wheelie = false;
            liftDecay = 0;
            wheelieLock = 20;
        }
    }
    if (wheelieLock) --wheelieLock;
    if (current.wheelie) {
        ++wheelieTicks;
        hardTurnTicks = automatic && std::abs(stick) > .85f ? hardTurnTicks + 1 : 0;
        const bool tooSlow = current.speed < 0 || current.speedRatio < .3f;
        if (wheelieTicks > 180 || hardTurnTicks > 15 || (tooSlow && wheelieTicks >= 15)) {
            current.wheelie = false;
            liftDecay = 0;
        } else {
            lift = std::min(.07f, lift + .01f);
            body.angular[0] *= .9f;
        }
    } else if (lift > 0) {
        liftDecay = std::max(-.03f, liftDecay - .001f);
        lift = std::max(0.f, lift + liftDecay);
    }
    if (lift > 0) {
        if (slope > .5f && wheelieTicks >= 15)
            current.wheelie = false;
        else
            body.steering[0] -= lift * (1 - std::abs(slope));
    }
}

void Driver::updateBike(float stick, bool drifting) {
    const bool inside = stats.driftType == 2;
    const bool slow = std::abs(current.speed) < 5;
    const float targetStep = spinning ? .15f : (!slow && inside ? .1f : .08f);
    const float targetLimit = spinning ? (inside ? 1.3f : 1.6f) : (slow ? .6f : 1.f);
    bankStep += .3f * (targetStep - bankStep);
    bankLimit += .3f * (targetLimit - bankLimit);
    float low = -bankLimit, high = bankLimit;
    const float strength = inside ? 1.f : .8f;
    float lateral = 0;
    // In a long flight the bank settles as in a wheelie, ahead of the drift, within the ordinary
    // limits and without the sideways push. The fork below still follows the stick.
    if (current.wheelie || longAir()) {
        bank *= .9f;
    } else if (drifting) {
        const int side = driftDirection();
        low = inside ? .7f : .8f;
        high = inside ? 1.5f : 1.2f;
        if (side > 0) {
            std::swap(low, high);
            low = -low;
            high = -high;
        }
        if (stick == 0)
            bank += .05f * ((side < 0 ? .5f : -.5f) - bank);
        else {
            bank += (inside ? .05f : .1f) * stick;
            lateral = -strength * stick;
        }
    } else if (std::abs(stick) > .2f) {
        bank += std::copysign(bankStep, stick);
        lateral = -std::copysign(strength, stick);
    } else {
        bank *= .9f;
    }
    if (bank < low || bank > high)
        bank = std::clamp(bank, low, high);
    else
        body.external = body.external + Position3{transform[0], transform[4], transform[8]} * lateral;
    body.steering[2] = bank * (drifting ? .05f * 1.3f : .05f);

    // The fork follows the rider's filtered steering one tick later.
    const float centered = forkLean * .9f;
    forkLean = centered + (std::abs(stick) > .2f ? std::copysign(.1f, stick) : 0.f);
    forkLimit += (std::abs(stick) - forkLimit) * .1f;
    if (std::abs(centered) > forkLimit) {
        if (std::abs(forkLean) > forkLimit) forkLean -= std::copysign(.1f, forkLean);
    } else {
        forkLean = std::clamp(forkLean, -forkLimit, forkLimit);
    }
    current.handlebarYaw = nextYaw;
    const float rate = drifting ? (inside ? 5.f : 20.f) : 15.f;
    float target = -forkLean * rate;
    // The drift offset follows the drift side, also while the stick crosses to the other side.
    if (drifting) target += float(driftDirection()) * (inside ? 5.f : 10.f);
    nextYaw = std::clamp(target, current.handlebarYaw - rate * .1f, current.handlebarYaw + rate * .1f);
}

Transform3 Driver::forkPose() const {
    if (geometry.fixedFork) return transform;
    const auto pivot = angleTransform(geometry.handlebarAngles, geometry.handlebar);
    return compose(compose(transform, pivot), angleTransform({0, current.handlebarYaw, 0}));
}

// A wheel pushed past its anchor bottoms out (0x80599690). The per-axis extremes of those
// overshoots, both starting at zero, move the whole body once (0x805979EC, 0x80596CFC). Without
// a chassis floor the bottomed wheels also give the body a landing impact of their own, which is
// not counted as another surface, and their normal becomes the body record's floor (bottomFloor).
// Returns the correction, which the suspensions add to their pivot.
Position3 Driver::bottomOut(const std::array<Suspension, 4>& casts, const std::array<Position3, 4>& arms) {
    Position3 low{}, high{}, arm{}, velocity{}, normal{};
    unsigned bottomed = 0;
    for (const unsigned i : geometry.activeHubs()) {
        const float reach = casts[i].reach();
        if (!(reach < 0)) continue;
        const auto push = casts[i].down * reach;
        for (unsigned axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], push[axis]);
            high[axis] = std::max(high[axis], push[axis]);
        }
        // Each wheel query carries the impact velocity of ten updates of the wheel gravity
        // downward (0x8059A278).
        arm = arm + arms[i];
        velocity = velocity + Position3{0, 10.f * wheelGravity, 0};
        normal = normal + casts[i].contact.floorNormal;
        ++bottomed;
    }
    if (!bottomed) return {};
    const auto shift = low + high;
    body.position = body.position + shift;
    if (!chassis.floor) {
        // The wheels' contact replaces the chassis floor fields and keeps its wall (0x805B78D0).
        auto landing = chassis;
        const float share = 1.f / float(bottomed);
        landing.arm = arm * share;
        landing.velocity = velocity * share;
        landing.floorNormal = normalized(normal);
        landing.floor = true;
        bottomFloor = landing.floorNormal;
        // 0x80572F4C: no bounce while boosting, inside a respawn boost window, on a half-pipe floor
        // touched this update (status +8 0x200) or in a half-pipe flight (+8 0x400), and after more
        // than 20 updates airborne a fast fall levers the impact only through its height.
        const bool bounce =
            !current.boosting && !earlyWindow && !lateWindow && !halfPipe.touched() && !halfPipe.flying();
        if (bounce && airFrames > 20 && body.velocity[1] < -50) landing.arm[0] = landing.arm[2] = 0;
        body.applyImpulse(landing, !bounce);
    }
    updatePose();
    return shift;
}

void Driver::updateContacts(Position3 previousRight) {
    // 0x80596CFC skips the body query while a half-pipe flight is held by its wall probe.
    const bool bodySkipped = halfPipe.holding();
    contacts = 0;
    // The body's queries run before the wheels' (0x805980D8).
    surfaces = chassis.surfaces;
    trickableFloor = tireRampFloor = tireOrdinaryFloor = false;
    tireContacts = 0;
    halfPipe.clearRamp();
    if (chassis.floor && (chassis.types & halfPipeType)) halfPipe.touchRamp();
    groundNormal = {};
    float traction = 0;
    lateralGrip = std::min(.8f, lateralGrip + .01f);
    float limit = 1;
    const auto heading = body.orientation.rotate({0, 0, 1});
    // 0x80596CFC sums the body's floor contact before the wheels'.
    FloorContacts floors;
    if (chassis.floor) floors.add(chassis.types & beltType, chassis.movement, chassis.water);
    // Every wheel casts from the same pose before any spring or grip (0x80596CFC). The contact
    // arms are measured from the body before the suspension correction.
    std::array<Suspension, 4> casts{};
    std::array<Position3, 4> arms{};
    const WheelPress press{items.pressY, items.travelScale};
    for (const unsigned i : geometry.activeHubs()) {
        const auto& axle = geometry.wheels[i];
        // The bike's tire probe uses the bank angle and the prior frame's right axis.
        const auto lateral = previousRight * (.3f * (axle.contactRadius * bank));
        const auto pose = geometry.bike && i == 0 ? forkPose() : transform;
        // 0x80599850: after a soft wall the wheel queries sweep from the kart's position.
        if (softWall.contact) hubs[i].previousProbe = body.position;
        casts[i] = Suspension::cast(course, axle, hubs[i], pose, 1, lateral, press);
        // Tires skip the course after a cannon until the body lands (0x805A5D70).
        if (afterCannon) casts[i].contact = {};
        arms[i] = casts[i].probe - body.position;
        // The wheel floor processing marks a half-pipe floor before the landing impact.
        if ((casts[i].contact.types & CoursePhysics::floorMask) && (casts[i].contact.types & halfPipeType))
            halfPipe.touchRamp();
    }
    bottomFloor.reset();
    const auto suspensionCorrection = bottomOut(casts, arms);
    const bool sea = course.physics().seaLevel().has_value();
    lowestTire.reset();
    for (const unsigned i : geometry.activeHubs()) {
        auto& wheel = hubs[i];
        const auto& axle = geometry.wheels[i];
        const auto& cast = casts[i];
        if (sea) {
            const float bottom = cast.tireBottom(wheel.tireRadius)[1];
            if (!lowestTire || bottom < *lowestTire) lowestTire = bottom;
        }
        const auto previous = wheel.center;
        const auto spring = cast.resolve(axle, wheel, body.external[1], stats.maxLift, suspensionCorrection, 1, press);
        if (!(cast.contact.types & CoursePhysics::floorMask)) continue;
        surfaces.add(cast.contact, true);
        floors.add(cast.contact.types & beltType, cast.contact.movement, waterFlags(cast.contact.waterVariant));
        if (cast.contact.types & stickyTypes) stickyRoad = true;
        if (cast.contact.floorAttribute & trickableAttribute) trickableFloor = true;
        ++contacts;
        ++tireContacts;
        const bool rampFace = cast.contact.types & 1u << 7;
        const bool trickable = cast.contact.floorAttribute & trickableAttribute;
        tireRampFloor = tireRampFloor || trickable || rampFace;
        tireOrdinaryFloor = tireOrdinaryFloor || !trickable || !rampFace;
        const unsigned type = cast.contact.floorAttribute & 31;
        limit = std::min(limit, stats.surfaceSpeed[type]);
        traction += stats.surfaceHandling[type];
        groundNormal = groundNormal + cast.contact.floorNormal;
        body.addSpring(spring, lift > 0);
        // The hub velocity keeps the suspension correction, which moved the hub with the body.
        auto velocity = wheel.center - previous - body.drive - body.conveyor - body.water;
        const auto shift = chassis.displacement;
        // Wheel slip excludes both the chassis-only correction and the
        // total displacement applied during collision resolution.
        velocity = velocity - shift - (correction + shift);
        // 0x8059A8EC: tires barely grip while a soft wall shoves the kart.
        body.applyGrip({cast.contact.floorNormal, velocity + Position3{0, wheelGravity * 10, 0}, arms[i], velocity,
                        heading, driveDirection, .1f, softWall.pushing ? .01f : lateralGrip, lift == 0});
    }
    if (chassis.floor) {
        if (chassis.types & stickyTypes) stickyRoad = true;
        if (chassis.deepestFloor & trickableAttribute) trickableFloor = true;
        groundNormal = groundNormal + chassis.floorNormal;
        const auto type = chassis.floorAttribute & 31;
        limit = std::min(limit, stats.surfaceSpeed[type]);
        traction += stats.surfaceHandling[type];
        ++contacts;
    } else if (bottomFloor) {
        // The bottomed wheels' floor joins the ground normal after the wheels (0x80594E84) and
        // lands a half-pipe flight, but adds no surface, carried object, boost or contact.
        groundNormal = groundNormal + *bottomFloor;
    }
    // A body floor always lands a half-pipe flight. Wheels land it unless the last wall probe
    // touched only type 28.
    if (chassis.floor || bottomFloor || (contacts && !halfPipe.wallOnly())) landHalfPipe();
    if (surfaces.jumpPad) jumpVariant = unsigned(surfaces.jumpVariant);
    // processFloor (0x8056EA04) runs for the body, then each wheel. The last floor query sets the
    // boost ramp variant or -1, and attribute 0x2000 or a jump pad marks trickable ground.
    if (surfaces.floor) rampType = surfaces.rampVariant;
    trickableGround = trickableFloor || surfaces.jumpPad;
    if (contacts || bottomFloor) {
        groundNormal = normalized(groundNormal);
        // The bottomed wheels' floor never lowers the wheels' speed factor.
        if (bottomFloor)
            nextHandling = bottomedHandling(traction, tireContacts, chassis.touched || bodySkipped);
        else
            nextHandling = traction / (contacts + (chassis.floor && contacts > 1 ? 1 : 0));
        surfaceLimit = limit;
        if (contacts) afterCannon = false;
    }
    // A route correction or a bullet detaches the kart from the road (status +8 bit 26, +0xC
    // bit 27). Off-road immunity (+8 bit 7) plays no part.
    body.conveyor = updateMovingRoad(roadVelocity, floors,
                                     {.direction = driveDirection,
                                      .airFrames = airFrames,
                                      .cpu = cpuControlled,
                                      .detached = correcting || items.bullet,
                                      .powered = items.powered()});
    updateWater(floors);
    updateSoftWall(casts);
}

// The next contact pass (0x80594BD4) reads this update's soft walls before anything moves.
void Driver::updateSoftWall(const std::array<Suspension, 4>& casts) {
    SoftWallContacts seen{.bike = geometry.bike,
                          .bodySoft = chassis.soft,
                          .bodyWall = chassis.sideWall,
                          .bodyWallNormal = chassis.wallNormal,
                          .bodyLift = chassis.sideWall && !chassis.floor ? chassis.displacement : Position3{},
                          .cornerPeak = cornerPeak};
    for (const unsigned i : geometry.activeHubs()) {
        const auto& cast = casts[i];
        seen.wheels[seen.wheelCount++] = {bool(cast.contact.softWall),
                                          bool(cast.contact.types & CoursePhysics::floorMask),
                                          cast.contact.softWall.normal, cast.probe[1] - cast.radius};
    }
    softWall.update(seen);
}

// KartCollideArea runs after the controls and before dynamics, from the position at that point.
void Driver::updateWaterArea() {
    if (currents) waterCurrent.updateArea(*currents, body.position);
}

// 0x80597D4C, the last step of the update after the moving road (0x80597A88), which reads the same
// floor count. The new persistent current becomes dynamics +0xC8 (body.water), which the next
// update's sticky road probe may project and its integration adds.
void Driver::updateWater(const FloorContacts& floors) {
    if (currents) waterCurrent.apply(*currents, floors, smoothedUp, correcting || items.bullet, body.water);
}

// 0x805758E4 and 0x8057F96C: the drive direction turns back to the body's forward. A flight
// longer than five updates boosts in slot 4 for 50 updates, with off-road invincibility (status
// +8 bit 7) as long, unless boosts are refused.
void Driver::landHalfPipe() {
    if (!halfPipe.end()) return;
    driveDirection = body.rotation.rotate({0, 0, 1});
    if (airFrames <= 5 || boostsRefused()) return;
    constexpr unsigned duration = 50;  // 100 after a special trick (808B5B2E)
    zipperTicks = std::max(zipperTicks, duration);
    immunityTicks = std::max(immunityTicks, duration);
    zipperCount = 0;
    zipperDrive = true;
}

bool Driver::receiveBump(const Driver& source, const DriverStats& initiator, Position3 tangent, Position3 normal,
                         float sign) {
    if (collisionCooldown) return false;
    const float ratio = source.stats.mass / stats.mass;
    const float magnitude = std::min(100.f, ratio * (3 + .11f * std::abs(source.current.speed)));
    const auto horizontal = onPlane(tangent, smoothedUp);
    const auto point =
        body.position + normal * ((.3f * (1 + float(initiator.weightClass))) * (-sign * geometry.radius));
    const auto scaled = horizontal * (sign * magnitude);
    const auto impulse = scaled - smoothedUp * dot(smoothedUp, scaled);
    body.force = body.force + impulse;
    body.force = body.force + impulse;
    current.bumped = true;
    // 0x807263CC projects the impulse on 0x80590C44, which despite its getBodyForward name reads
    // pose column 0 (phys+0x9C, +0xAC, +0xBC): the body's lateral axis, not its forward one.
    current.bumpLateral = dot({transform[0], transform[4], transform[8]}, impulse);
    const auto arm = body.orientation.inverseRotate(point - body.position);
    const auto twist = cross(arm, body.orientation.inverseRotate(impulse));
    body.torque = body.torque + twist * initiator.bumpTorque;
    const float speed = std::abs(current.speed);
    current.speed = std::copysign(std::max(.5f * speed, speed - .5f * magnitude), current.speed);
    const auto roll = cross(horizontal, {source.transform[2], source.transform[6], source.transform[10]});
    body.angular[2] += (roll[1] < 0 ? 1.f : -1.f) * (.05f * magnitude);
    collisionCooldown = 10;
    lateralGrip = .01f;
    return true;
}

unsigned Driver::collideKart(Driver& other) {
    // Karts entering, riding or landing from a cannon do not bump (0x8056F7F0).
    if (cannonBusy() || other.cannonBusy()) return 0;
    const auto extent = geometry.radius + other.geometry.radius;
    const auto distance = other.body.position - body.position;
    if (dot(distance, distance) > extent * extent) return 0;
    const auto ours = body.centers(geometry);
    const auto theirs = other.body.centers(other.geometry);
    Position3 low{}, high{};
    for (unsigned i = 0; i < geometry.bodyCount; ++i) {
        for (unsigned j = 0; j < other.geometry.bodyCount; ++j) {
            const auto between = theirs[j] - ours[i];
            const float d = dot(between, between);
            const float r = geometry.body[i].radius + other.geometry.body[j].radius;
            if (d >= r * r) continue;
            const auto separation = normalized(between) * (root(r * r) - root(d));
            for (unsigned k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], separation[k]);
                high[k] = std::max(high[k], separation[k]);
            }
        }
    }
    const auto overlap = low + high;
    const float depth = dot(overlap, overlap);
    if (depth <= epsilon) return 0;
    const auto midpoint = (body.position + other.body.position) * .5f;
    const auto sideOf = [&](const Driver& driver) {
        const auto& basis = driver.transform;
        return dot({basis[0], basis[4], basis[8]}, midpoint - driver.body.position) > 0 ? 1.f : -1.f;
    };
    current.kartImpactSide = sideOf(*this);
    other.current.kartImpactSide = sideOf(other);
    const auto normal = normalized(overlap);
    const auto delta = normal * (.5f * root(depth));
    correction = correction - delta;
    other.correction = other.correction + delta;
    const auto lateral = [](const Driver& kart, Position3 vector) {
        const auto& pose = kart.transform;
        const auto side = onPlane({pose[0], pose[4], pose[8]}, kart.driveDirection);
        return normalized(side * dot(side, vector));
    };
    const auto outward = lateral(other, normal);
    const auto inward = lateral(*this, outward);
    const bool otherTook = other.receiveBump(*this, stats, outward, normal, 1);
    const bool selfTook = receiveBump(other, stats, inward, normal, -1);
    return unsigned(otherTook) | unsigned(selfTook) << 1;
}

void Driver::setItems(const race::ItemDrive& drive) {
    // A cannon flight hides the drive, not the ride, so only the ride's first drive starts it.
    const bool started = drive.bullet && !riding;
    riding = drive.bullet;
    items = inCannon() ? race::ItemDrive{} : drive;
    if (items.action.began) beginAction();
    if (started && items.bullet) startBullet();
}

// The movement reset of an accepted KartAction (KartMove vtable +0x24: 0x8058348C, and 0x80588950
// for bikes): every boost slot, the boost ramp, off-road immunity, a half-pipe flight with its
// forced acceleration and a trick end, and a bike lowers its wheelie. The mushroom's own timer
// (+0x188) runs on. A zero start factor also ends a hop or drift and its charge (0x8057E348);
// otherwise the drift ends on the next update with the controls, refused its mini-turbo.
void Driver::beginAction() {
    resetMotion();
    if (items.action.endsDrift) endDrift();
}

// A bullet's start (0x805858AC) resets the movement through KartMove vtable +0x2c (0x805837CC,
// and 0x80588CAC for bikes): the action's reset, also ending a jump pad and the drift with its
// charge (0x8057E348), and the drive direction follows the body.
void Driver::startBullet() {
    resetMotion();
    jump = {};
    endDrift();
    driveDirection = body.rotation.rotate({0, 0, 1});
}

void Driver::resetMotion() {
    boostTicks = panelTicks = zipperTicks = rampTicks = immunityTicks = 0;
    ultraBoost = false;
    ramp = immune = false;
    zipperCount = 0;
    zipperDrive = false;
    if (halfPipe.end()) driveDirection = body.rotation.rotate({0, 0, 1});
    if (const auto settle = trickState.end()) body.stuntDecay = body.stuntDecay * *settle;
    if (geometry.bike) {
        current.wheelie = false;
        liftDecay = 0;
    }
    current.boosting = false;
    current.boostSlot = 0;
    current.tricking = false;
}

void Driver::endDrift() {
    hopping = sliding = slipDrift = autoDrifting = false;
    hopSide = 0;
    hopFrames = turboCharge = superCharge = driftFrames = 0;
    manualSlip = slip = 0;
    current.drifting = current.hopping = false;
    current.driftAngle = 0;
}

void Driver::enterCannon() {
    const unsigned index = unsigned(pendingCannon);
    pendingCannon = -1;
    // A trigger without a usable marker or profile leaves the kart driving normally.
    if (!flight.start(*cannons, index, vector(body.position), stats.topSpeed)) return;
    cannonIndex = int(index);
    afterCannon = false;
    // PlayerSub10_enterCannon ends boosts, drifts, hops, wheelies and the surface effects, and
    // resets the rigid body's motion before the first flight tick. A respawn landing ends too.
    boostTicks = panelTicks = rampTicks = immunityTicks = mushroomTicks = stallTicks = 0;
    ramp = immune = false;
    halfPipe.reset();
    zipperTicks = zipperCount = 0;
    zipperDrive = false;
    jump = {};
    spinning = standstillReady = false;
    standstillTicks = 0;
    rescueState = Rescue::none;
    earlyWindow = lateWindow = 0;
    rescueArmed = false;
    hopping = sliding = slipDrift = false;
    hopSide = 0;
    turboCharge = superCharge = driftFrames = 0;
    ultraBoost = false;
    autoDrifting = false;
    slip = manualSlip = driftBonus = 0;
    landingTurn = 0;
    landingDirection.reset();
    current.wheelie = false;
    lift = liftDecay = 0;
    wheelieTicks = hardTurnTicks = 0;
    dive = 0;
    brake = Brake::released;
    body.external = body.angular = body.velocity = body.force = body.torque = body.drive = {};
    body.lean = body.extra = {};
}

// One tick of PlayerSub10_updateCannon. Returns false on the exit tick, which then
// integrates normally with the launch velocity.
bool Driver::flyCannon() {
    const auto step = flight.step();
    const auto launch = point(flight.direction());
    current.speed = step.speed;
    current.boosting = false;
    current.boostSlot = 0;
    driveDirection = current.direction = launch;
    directionDelta = {};
    body.external = {};
    ++airFrames;
    if (step.finished) {
        afterCannon = true;
        body.drive = launch * step.speed;
        current.travelDirection = launch;
        return false;
    }
    // The up axis is perpendicular to aim in its vertical plane (0x805AE7B4).
    const auto aim = point(step.aim);
    const auto up = unit(cross(aim, unit(cross({0, 1, 0}, aim))));
    if (dot(up, up) > epsilon) smoothedUp = body.up = up;
    body.rotation = body.orientation = cannonTurn(body.rotation, aim, smoothedUp);
    const auto position = point(step.position);
    // Ordinary integration is skipped. Velocity only reports the displacement.
    body.velocity = position - body.position;
    body.position = position;
    return true;
}

// End of a flight tick: no course or kart contact, and the tires follow the body.
void Driver::carryCannon() {
    chassis = {};
    current.wallContact = false;
    const auto previous = current.position;
    updatePose();
    // PlayerSub18_initHitboxes still runs, so the first swept body query after the exit starts
    // from the last carried pose rather than the entrance.
    probes = body.centers(geometry);
    current.audienceZone = course.sphere(current.position, previous, 100.f, CoursePhysics::audienceMask).audienceZone;
    // The flight skips the wheel collision update, which keeps each effective tire radius.
    for (unsigned i = 0; i < hubs.size(); ++i) {
        const float radius = hubs[i].tireRadius;
        hubs[i].reset(geometry.wheels[i], transform);
        hubs[i].tireRadius = radius;
    }
    contacts = 0;
    groundNormal = {};
    lowestTire.reset();
    // The flight still runs the water step, without floors.
    updateWater({});
    current.cannon = cannonIndex;
    current.afterCannon = false;
    // The flight runs no control or sensor update, so the entry's air start, drift, hop, jump pad
    // and route trigger must not carry into the CPU's view of it.
    current.airStart = current.drifting = current.hopping = current.jumpPad = current.routeTrigger = false;
    current.driftAngle = 0;
    ++age;
}

void Driver::beginStep(DriverInput input) {
    cpuControlled = input.cpu.has_value();
    correcting = input.cpu && input.cpu->correcting;
    const bool pressed = input.accelerate && !acceleratePrevious;
    acceleratePrevious = input.accelerate;
    suspended = false;
    if (pendingCannon >= 0) enterCannon();
    const bool carried = flight.active();
    // 0x80596480 restores gravity before every update, which only the fast fall and the dive change.
    body.gravity = wheelGravity = -1.3f;
    // The fast fall reads the stick before a fall or damage reaction drops the controls.
    rawVertical = std::clamp(input.vertical, -1.f, 1.f);
    releasing = false;
    if (frozen) {
        suspended = true;
        current.bumped = false;
        current.bumpLateral = 0;
        current.wallImpact = {};
        current.kartImpactSide = 0;
        return;
    }
    // A falling kart takes no controls (status +4 bits 0 to 2 clear).
    if (rescueState == Rescue::falling) input = {.racing = input.racing};
    if (rescueState == Rescue::lowering) {
        // 0x80579A50 moves the kart down before dynamics, which it holds (dynamics +0x171)
        // until the update with count 110 releases it. The air time counts on from the
        // relocation, as status +0x1C does, so the released kart is already in a long flight.
        body.position[1] -= lowering.step;
        if (lowerCount++ < lowering.held) {
            if (lowerCount > 1) ++airFrames;
            suspended = true;
            current.bumped = false;
            current.bumpLateral = 0;
            current.wallImpact = {};
            current.kartImpactSide = 0;
            updatePose();
            updateWaterArea();
            return;
        }
        rescueState = Rescue::landing;
        rescueArmed = true;
        releasing = true;
    }
    if (input.racing) updateRespawnBoost(pressed);
    const bool locked = input.racing && items.action.locked;
    const bool heldDrift = input.drift;
    if (locked) {
        // A damage reaction takes the controls (KartAction, status +8 bit 0). The wheel's stick
        // filter keeps no steering from before it.
        input.accelerate = input.brake = input.drift = input.wheel = false;
        input.steering = input.vertical = 0;
        input.trick = 0;
        if (input.cpu) input.cpu->target.reset(), input.cpu->turn = 0;
    } else if (input.racing && items.bullet) {
        // A bullet steers itself along the item route at full throttle. Its kart update skips
        // the trick, wheelie and automatic drift updates (0x805788DC).
        input.accelerate = true;
        input.brake = input.drift = input.wheel = false;
        input.steering = input.vertical = 0;
        input.trick = 0;
        if (!input.cpu) input.cpu = CpuInput{};
        input.cpu->target = Position3{items.bulletTarget.x, items.bulletTarget.y, items.bulletTarget.z};
        input.cpu->rateScale = 2;
        input.cpu->turn = 0;
    }
    if (const auto& push = items.action.push; input.racing && (items.action.replaceVertical || dot(push, push) > 0)) {
        if (items.action.replaceVertical)
            body.external = {push.x, push.y, push.z};
        else
            body.external = body.external + Position3{push.x, push.y, push.z};
    }
    if (input.racing && items.action.noRise) body.external[1] = std::min(body.external[1], 0.f);
    if (!carried && input.cpu) {
        // The AI runs before physics on the previous tick's state. While drifting it aims
        // the drive direction in the smoothed up plane (KartMove+0x74) instead. The direction
        // is read before a drift angle compensation turns the body (0x807314A0).
        const bool drifting = input.cpu->drifting;
        const auto direction = !drifting        ? body.rotation.rotate({0, 0, 1})
                               : airFrames > 5 ? driveDirection
                                               : onPlane(driveDirection, smoothedUp);
        if (input.cpu->turn != 0) body.rotation = axisTurn(body.rotation, smoothedUp, input.cpu->turn);
        if (input.cpu->target)
            body.rotation = aimRotation(body.rotation, direction, smoothedUp, *input.cpu->target - body.position,
                                        (drifting ? .05f : .04f) * input.cpu->rateScale);
    }
    if (collisionCooldown) --collisionCooldown;
    current.wallImpact = {};
    current.kartImpactSide = 0;
    current.bumped = false;
    current.bumpLateral = 0;
    current.airborne = !contacts;
    correction = {};
    if (!carried) {
        updateControls(input);
        // The fresh drift press (status +4 bit 7, 0x8059487C) compares the raw buttons, so a drift
        // held through the reaction is no new press after it.
        if (locked) driftHeld = heldDrift;
    } else if (flyCannon()) {
        updateWaterArea();
        return;
    }
    updateWaterArea();
    if (geometry.bike) {
        const float weight = current.speed < 0 ? 0 : std::min(1.f, 2 * current.speedRatio);
        body.bikeUp = normalized(body.up * weight + Position3{0, 1, 0} * (1 - weight));
        if (dot(body.bikeUp, body.bikeUp) <= epsilon) body.bikeUp = body.up;
    }
    body.integrate(hardSpeedLimit(stats, items.bullet));
}

void Driver::endStep() {
    if (suspended) return;
    if (flight.active()) {
        carryCannon();
        return;
    }
    body.position = body.position + correction;
    // 0x80596E50: the soft wall shove comes before the corner push and joins the correction.
    if (softWall.pushing) {
        const auto push = softWall.push(smoothedUp, items.pressY);
        body.position = body.position + push;
        correction = correction + push;
    }
    if (chassis.cornerPush) {
        cornerPush = chassis.cornerPush;
        cornerFrames = 5;
    }
    if (cornerFrames) {
        --cornerFrames;
        auto push = body.rotation.rotate({1, 0, 0}) * (2 * cornerPush);
        push[1] = 0;
        body.position = body.position + push;
        correction = correction + push;
    }
    // 0x80594BD4 maps the last update's body walls into status +4 bits 5 and 6 before this
    // update's body queries. 0x805B6A9C drops a wall for type 28, which no body sphere queries,
    // and while a steep soft wall holds (dropsSteepWall).
    const bool againstWall = chassis.wall;
    chassis = body.collide(course, geometry, probes, items.pressY,
                           softWall.steep ? std::optional{softWall.normal} : std::nullopt);
    cornerPeak = std::max(cornerPeak, chassis.cornerPeak);
    // The trigger takes effect at the start of the next tick (PlayerSub_update). Falling and
    // lowering karts are already out of the race's control.
    const bool rescued = rescueState == Rescue::falling || rescueState == Rescue::lowering;
    if (chassis.cannon >= 0 && cannons && !rescued) pendingCannon = chassis.cannon;
    current.wallContact = chassis.wall;
    body.applyImpulse(chassis, current.boosting);
    const auto previous = current.position;
    checkFallBoundary(previous, againstWall);
    const Position3 previousRight{transform[0], transform[4], transform[8]};
    updatePose();
    current.audienceZone = course.sphere(current.position, previous, 100.f, CoursePhysics::audienceMask).audienceZone;
    updateContacts(previousRight);
    // A pressed kart's next sweeps start from this final pose and press. Unpressed, this update's
    // query centers stand in for them, as collide() left them.
    if (items.pressY != 1) probes = sweptProbes(geometry, transform, items.pressY);
    current.cannon = -1;
    current.afterCannon = afterCannon;
    ++age;
    current.drifting = sliding;
    current.hopping = hopping;
    current.jumpPad = jump.maximum > 0;
    current.driftAngle = manualSlip;
    current.driftSpeed = stats.driftThreshold * stats.topSpeed < current.speed;
}

const DriverState& Driver::advance(DriverInput input) {
    beginStep(input);
    endStep();
    return current;
}

void Driver::advanceAll(std::span<Driver* const> drivers, std::span<const DriverInput> inputs,
                        std::vector<race::KartContact>* contacts) {
    if (drivers.size() != inputs.size()) throw std::invalid_argument("Each driver needs one input");
    for (std::size_t i = 0; i < drivers.size(); ++i) {
        if (!drivers[i] || &drivers[i]->course.physics() != &drivers.front()->course.physics())
            throw std::invalid_argument("Drivers must share a course");
        for (std::size_t j = 0; j < i; ++j)
            if (drivers[i] == drivers[j]) throw std::invalid_argument("Duplicate driver");
    }
    for (std::size_t i = 0; i < drivers.size(); ++i) drivers[i]->beginStep(inputs[i]);
    for (std::size_t i = 0; i < drivers.size(); ++i) {
        // A kart held above its respawn marker has no dynamics this update.
        for (std::size_t j = i + 1; j < drivers.size(); ++j) {
            if (drivers[i]->suspended || drivers[j]->suspended || drivers[i]->ghost || drivers[j]->ghost) continue;
            const unsigned took = drivers[i]->collideKart(*drivers[j]);
            if (contacts && took & 1) contacts->push_back({unsigned(i), unsigned(j)});
            if (contacts && took & 2) contacts->push_back({unsigned(j), unsigned(i)});
        }
        drivers[i]->endStep();
    }
}

}  // namespace native::course
