#include "moving_objects.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "kinoko.hpp"
#include "physics_math.hpp"
#include "table_trig.hpp"

namespace native::course {
namespace {
constexpr std::uint16_t escalatorId = 606, escalatorGroupId = 608, wallId = 203, flamePoleId = 509;
constexpr std::uint16_t bulldozerLeftId = 504, bulldozerRightId = 505, rouletteId = 518, ringId = 529;
// The roulette turns 0.002 radians an update. Its collision matches the original one update
// behind the race timer, as measured in a recorded race.
constexpr float rouletteRate = .002f;
constexpr float degree = std::numbers::pi_v<float> / 180;  // 0x3C8EFA35, as Obj_construct uses

// PSMTXMultVec (0x8019A91C), which EGG::Matrix34f::multVector calls: x' = fma(m02, z, m00 x) + (m03 + m01 y).
Position3 multVector(const std::array<float, 12>& m, const Position3& v) {
    Position3 out;
    for (int r = 0; r < 3; ++r) {
        const float* row = &m[r * 4];
        out[r] = std::fma(row[2], v[2], row[0] * v[0]) + (row[3] + row[1] * v[1]);
    }
    return out;
}

Position3 add(const Position3& a, const Position3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Position3 scaled(const Position3& v, float s) { return {v[0] * s, v[1] * s, v[2] * s}; }

// An escalator's speed changes slow to zero over 240 updates, hold it for 50 and rise to the new
// speed over another 240 (0x808D4EF8, 0x808D4EFC).
constexpr float ramp = 240, rest = 50;
}  // namespace

bool MovingObject::covers(std::uint16_t objectId) {
    return objectId == escalatorId || objectId == escalatorGroupId || objectId == wallId || objectId == flamePoleId ||
           objectId == bulldozerLeftId || objectId == bulldozerRightId || objectId == rouletteId || objectId == ringId;
}

std::string MovingObject::collisionFile(std::uint16_t objectId, std::int16_t firstSetting) {
    switch (objectId) {
        case escalatorId:
        case escalatorGroupId: return "escalator.kcl";
        case wallId: return "wlwallgc.kcl";
        case flamePoleId: return "flamepole.kcl";
        case bulldozerLeftId: return "bulldozer_left.kcl";
        case bulldozerRightId: return "bulldozer_right.kcl";
        case rouletteId: return "casino_roulette.kcl";
        // "RM_ring%d" of setting 0 (0x80811E48).
        case ringId: return "rm_ring" + std::to_string(firstSetting) + ".kcl";
        default: return {};
    }
}

// The group's children are escalators and draw that model.
std::string MovingObject::modelFile(std::uint16_t objectId) {
    return objectId == escalatorId || objectId == escalatorGroupId ? "escalator" : std::string{};
}

// ObjEscalator_construct (0x807FFB20): the speeds are settings 1, 3 and 5 times 0.15 / 100, negated
// for a group's second flight, and change at settings 2 and 4 times 60. The height gate comes from
// the placement before a group moves its children.
std::vector<MovingObject> MovingObject::make(std::uint16_t objectId, Position3 position, Position3 rotationDegrees,
                                             Position3 scale, const std::array<std::uint16_t, 8>& settings) {
    if (!covers(objectId)) return {};
    const auto setting = [&](unsigned i) { return std::int16_t(settings[i]); };
    MovingObject object;
    for (unsigned i = 0; i < 3; ++i) object.radians[i] = rotationDegrees[i] * degree;
    object.base = position;
    object.size = scale;
    object.scale = scale[1];
    if (objectId == wallId) {
        // 0x8086BC1C: settings 0 and 1 hold at each end, 2 is the speed, 3 the distance and 4 the
        // delay. The far end lies the distance along -Z of the unscaled matrix (0x80821640).
        object.type = Kind::wall;
        const auto distance = std::uint32_t(std::int32_t(setting(3)));
        const auto matrix = ObjectFrame::makeRT(object.radians, position);
        const Position3 forward{matrix[2], matrix[6], matrix[10]};
        const auto reach = scaled(forward, float(distance));
        object.end = {position[0] - reach[0], position[1] - reach[1], position[2] - reach[2]};
        object.delay = std::uint32_t(std::int32_t(setting(4)));
        object.still = setting(2) == 0;
        if (!object.still) {
            object.travel = distance / std::uint32_t(std::int32_t(setting(2)));
            const auto first = std::uint32_t(std::int32_t(setting(0))), second = std::uint32_t(std::int32_t(setting(1)));
            object.marks = {first, first + object.travel, first + object.travel + second};
            object.cycle = object.marks[2] + object.travel;
        }
        return {object};
    }
    if (objectId == bulldozerLeftId || objectId == bulldozerRightId) {
        // 0x807FD938: settings 1 to 4 are the range, the travel time (at least 2), the phase offset
        // in half updates and the hold. The cycle is the travel plus both holds, all in shorts.
        object.type = Kind::bulldozer;
        object.left = objectId == bulldozerLeftId;
        object.range = float(setting(1));
        object.push = std::max<std::int16_t>(setting(2), 2);
        object.start = std::int16_t(setting(3) * 2);
        object.hold = setting(4);
        object.period = std::int16_t(object.push + object.hold * 2);
        object.half = std::int16_t(object.period / 2);
        object.angleStep = (2 * std::numbers::pi_v<float>) / float(object.push);
        return {object};
    }
    if (objectId == rouletteId) {
        object.type = Kind::roulette;
        return {object};
    }
    if (objectId == ringId) {
        // 0x80811E48: setting 1 is the delay in seconds (zero never starts), setting 2 the shake in
        // seconds and setting 3 the wait in updates.
        object.type = Kind::ring;
        object.ringTimed = setting(1) != 0;
        object.ringDelay = setting(1) * 60;
        object.ringShake = setting(2) * 60;
        object.ringWait = setting(3);
        return {object};
    }
    if (objectId == flamePoleId) {
        // 0x8067E6F4: settings 0 to 2 are the extra hold, the start delay and the largest scale.
        object.type = Kind::flamePole;
        object.poleHold = setting(0);
        object.poleDelay = setting(1);
        object.largest = float(setting(2));
        if (object.largest == 0) return {};
        object.growth = (object.largest - 1.f) / 138.f;
        return {object};
    }
    auto step = object;
    step.type = Kind::escalator;
    for (unsigned i = 0; i < 3; ++i) step.speeds[i] = (.15f * float(setting(1 + 2 * i))) / 100.f;
    step.changes = {setting(2) * 60, setting(4) * 60};
    step.low = position[1] + 87.5f;    // (0.5 * 17.5) * 10
    step.high = position[1] + 1750.f;  // (10 * 17.5) * 10
    // makeR of the rotation times (0, 10, -30) (0x808D4EF0, 0x808D4EF4).
    step.slope = multVector(ObjectFrame::makeRT(step.radians, {}), {0, 10, -30});
    if (objectId == escalatorId) return {step};

    // ObjEscalatorGroup_construct: the group stands 510 up and 50 along Z, and its two flights sit
    // at R (+-1465, -510, -50) from there, through the unscaled matrix (0x80821640).
    const auto group = add(position, {0, 510, 50});
    const auto matrix = ObjectFrame::makeRT(step.radians, group);
    auto second = step;
    step.base = add(group, ObjectFrame::multVector33(matrix, {1465, -510, -50}));
    second.base = add(group, ObjectFrame::multVector33(matrix, {-1465, -510, -50}));
    for (auto& speed : second.speeds) speed = -1.f * speed;
    return {step, second};
}

// 0x80800FBC: the instantaneous speed on the race timer.
float MovingObject::speed(std::int32_t raceTimer) const {
    const float time = float(raceTimer);
    for (unsigned i = 0; i < changes.size(); ++i) {
        const std::int32_t change = changes[i];
        const float at = float(change), before = speeds[i], after = speeds[i + 1];
        if (time < at - ramp) return before;
        if (raceTimer < change) return (before * float(change - raceTimer)) / ramp;
        if (time <= at + rest) return 0;
        if (time < ramp + (at + rest)) return (after * (time - (at + rest))) / ramp;
    }
    return speeds[2];
}

// 0x80800ABC: the distance scrolled since the race began, integrated over its seven intervals in
// whole updates, in tenths, modulo one step of 20.
float MovingObject::scroll(std::int32_t raceTimer) const {
    const float time = float(raceTimer), first = float(changes[0]), second = float(changes[1]);
    const auto clamp = [](std::int32_t value) { return std::max<std::int32_t>(value, 0); };
    const auto limited = [](float value, std::int32_t limit) { return std::min(std::int32_t(value), limit); };
    constexpr auto full = std::int32_t(ramp);
    const std::int32_t cruise = clamp(std::min(raceTimer, std::int32_t(first - ramp)));
    const std::int32_t slowing = clamp(limited(time - (first - ramp), full));
    const std::int32_t rising = clamp(limited(time - (first + rest), full));
    const std::int32_t middle =
        clamp(limited(time - (ramp + (first + rest)), std::int32_t((second - ramp) - (ramp + (first + rest)))));
    const std::int32_t slowingAgain = clamp(limited(time - (second - ramp), full));
    const std::int32_t risingAgain = clamp(limited(time - (second + rest), full));
    const std::int32_t last = clamp(std::int32_t(time - (ramp + (second + rest))));

    // The constant stretches multiply in single precision. The ramps mix single and double
    // steps exactly as the original orders them.
    const auto [v0, v1, v2] = speeds;
    const auto slowed = [&](std::int32_t elapsed, float from) {
        const float remaining = 1.f - float(elapsed) / ramp;
        return (.5 * double(elapsed)) * double(from + from * remaining);
    };
    const auto risen = [&](std::int32_t elapsed, float to) {
        return (double(elapsed) * ((.5 * double(elapsed)) * double(to))) / double(ramp);
    };
    double sum = double(float(cruise) * v0) + slowed(slowing, v0);
    sum = risen(rising, v1) + sum;
    sum = double(float(middle) * v1) + sum;
    sum = slowed(slowingAgain, v1) + sum;
    sum = risen(risingAgain, v2) + sum;
    sum = double(float(last) * v2) + sum;
    const auto tenths = std::int32_t(10.f * float(sum));
    float phase = float(tenths % 200);
    if (phase < 0) phase += 200.f;
    return phase / 10.f;
}

// 0x8086BF30: after the delay, hold at the placement, travel to the far end, hold and travel
// back, in whole updates. Unsigned like the original. The remainder is formed as u - (u / c) c,
// which leaves the count whole for a zero cycle, and a zero travel time moves in one step.
Position3 MovingObject::slide(std::int32_t raceTimer) const {
    if (still) return base;
    const auto timer = std::uint32_t(raceTimer);
    const std::uint32_t elapsed = timer < delay ? 0 : timer - delay;
    const std::uint32_t phase = cycle ? elapsed % cycle : elapsed;
    float share = 1;
    if (phase < marks[0]) share = 0;
    else if (phase < marks[1]) share = float(phase - marks[0]) / float(travel);
    else if (phase >= marks[2]) share = travel ? 1.f - float(phase - marks[2]) / float(travel) : 0.f;
    const Position3 span{end[0] - base[0], end[1] - base[1], end[2] - base[2]};
    return add(base, scaled(span, share));
}

// 0x8067FC50: unit scale until the delay, then a cycle of 540 updates plus the hold. The scale
// rises to the largest by update 138, holds through 307, falls back by 46 steps' worth by 352,
// keeps falling to at least one until 537, and stays at one for the rest. The marks are the
// truncated shares 0.3, 0.1, 1/7, 0.2 and 0.4 of 540 (6/7) that 0x8067EC94 adds up.
float MovingObject::flameScale(std::int32_t raceTimer) const {
    if (raceTimer < poleDelay) return 1;
    // A zero cycle keeps the count whole, as the original's remainder does.
    const std::int32_t elapsed = raceTimer - poleDelay, cycleLength = poleHold + 540;
    const std::int32_t phase = cycleLength ? elapsed % cycleLength : elapsed;
    constexpr std::int32_t risen = 138, turn = 261, fallen = 353, floor = 538, half = 92 / 2;
    if (phase >= floor) return 1;
    if (phase >= fallen) {
        const float shrunk = (largest - growth * float(half)) - growth * float(phase - fallen);
        return shrunk < 1 ? 1.f : shrunk;
    }
    if (phase >= turn) return phase - turn > half ? largest - growth * float(phase - turn - half) : largest;
    if (phase >= risen) return largest;
    if (phase < 0) return 1;
    const float grown = 1.f + growth * float(phase);
    return grown > largest ? largest : grown;
}

// 0x807FDE5C: the offset is half the range times one plus the table cosine of 2 pi over the
// travel time times the moving phase. Within the cycle it falls from the full range to zero over
// the first half of the travel, holds, rises back over the second half and holds. A zero cycle
// keeps the counter whole, as the original's remainder by zero leaves it.
float MovingObject::bulldozerOffset(std::int32_t raceTimer) const {
    const std::int32_t counter = start + raceTimer;
    std::int32_t phase = period ? counter % period : counter;
    if (phase < half - hold) {
    } else if (phase < half) {
        phase = push / 2;
    } else if (phase < period - hold) {
        phase -= hold;
    } else {
        phase = push;
    }
    const float turned = trig::cosIndex(angleStep * float(phase) * trig::indexPerRadian);
    return range * (1.f + turned) * .5f;
}

// 0x80812E48, once per object update: each stage counts its own updates and ends when the count
// passes its length. After the delay, the shake and the wait, the ring drops 0.1 times the count
// each update until it is below -10000, and leaves the course on the next update. The collision
// follows the ring's position (0x80812850). The shake moves only the model and is not drawn.
ObjectPose MovingObject::ringPose(std::uint32_t updates) const {
    ObjectPose at{base, radians, scale, size};
    if (!ringTimed) return at;
    const auto ends = [](std::int64_t from, std::int32_t length) { return from + std::max(length, 0) + 1; };
    const std::int64_t dropStart = ends(ends(ends(0, ringDelay), ringShake), ringWait);
    float y = base[1];
    for (std::int64_t count = 1; dropStart + count <= std::int64_t(updates); ++count) {
        if (y < -10000.f) {
            at.removed = true;
            break;
        }
        y -= .1f * float(count);
    }
    at.position[1] = y;
    return at;
}

ObjectPose MovingObject::pose(const ObjectClock& clock) const {
    return type == Kind::ring ? ringPose(clock.updates) : pose(clock.raceTimer);
}

ObjectPose MovingObject::pose(std::int32_t raceTimer) const {
    switch (type) {
        case Kind::bulldozer: {
            // 0x807FE534: the left machine adds the offset to X and the right one subtracts it.
            auto at = base;
            const float offset = bulldozerOffset(raceTimer);
            at[0] = left ? base[0] + offset : base[0] - offset;
            return {at, radians, scale, size};
        }
        case Kind::roulette: {
            auto turned = radians;
            turned[1] += rouletteRate * float(std::max(0, raceTimer - 1));
            return {base, turned, scale, size};
        }
        case Kind::ring: return {base, radians, scale, size};
        case Kind::escalator:
            // 0x808008FC: the steps stand at their base plus the scroll along the slope.
            return {add(base, scaled(slope, scroll(raceTimer))), radians, scale, size};
        case Kind::wall: return {slide(raceTimer), radians, scale, size};
        case Kind::flamePole: {
            // The object's own scale becomes the flame's, which also scales its collision.
            const float flame = flameScale(raceTimer);
            return {base, radians, flame, {flame, flame, flame}};
        }
    }
    return {base, radians, scale, size};
}

ObjectPose MovingObject::between(const ObjectClock& clock, const ObjectClock& next, float fraction) const {
    const auto raceTimer = clock.raceTimer, nextTimer = next.raceTimer;
    if (type == Kind::escalator) {
        const float start = scroll(raceTimer);
        float change = scroll(nextTimer) - start;
        if (change > 10) change -= 20;
        if (change < -10) change += 20;
        return {add(base, scaled(slope, start + change * fraction)), radians, scale, size};
    }
    const auto from = pose(clock), to = pose(next);
    ObjectPose blended = from;
    for (unsigned i = 0; i < 3; ++i) {
        blended.position[i] = std::lerp(from.position[i], to.position[i], fraction);
        blended.radians[i] = std::lerp(from.radians[i], to.radians[i], fraction);
        blended.size[i] = std::lerp(from.size[i], to.size[i], fraction);
    }
    blended.scale = std::lerp(from.scale, to.scale, fraction);
    return blended;
}

bool MovingObject::reaches(Position3 center) const {
    return type != Kind::escalator || (low < center[1] && center[1] < high);
}

// 0x808011CC: the speed at this update along the slope (Vec3_fromScale).
std::optional<Position3> MovingObject::surfaceVelocity(std::int32_t raceTimer) const {
    if (type != Kind::escalator) return std::nullopt;
    return scaled(slope, speed(raceTimer));
}

// 0x808008FC, 0x807FDC50, 0x8086C108 and 0x80812E48: each update subtracts the position it had
// before from the one it moved to.
Position3 MovingObject::movement(const ObjectClock& clock) const {
    if (type == Kind::escalator) return *surfaceVelocity(clock.raceTimer);
    if (type != Kind::wall && type != Kind::bulldozer && type != Kind::ring) return {};
    const ObjectClock before{clock.updates ? clock.updates - 1 : 0, std::max(0, clock.raceTimer - 1)};
    const auto now = pose(clock).position, then = pose(before).position;
    return {now[0] - then[0], now[1] - then[1], now[2] - then[2]};
}

// 0x8086B33C and 0x8086B720: the turn is makeR(0, 0.002, 0) (0x808B2084), both radii come from
// FrSqrt and the plane is XZ about the course origin, where the only placement stands.
Position3 MovingObject::turnMovement(Position3 center) const {
    const auto radius = [](float x, float z) { return math::root(x * x + z * z); };
    const auto turn = ObjectFrame::makeRT({0, rouletteRate, 0}, {});
    const float x = center[0], z = center[2], before = radius(x, z);
    float turnedX = turn[0] * x + turn[2] * z, turnedZ = turn[8] * x + turn[10] * z;
    if (const float after = radius(turnedX, turnedZ); after > 0) {
        const float scale = before / after;
        turnedX = turnedX * scale, turnedZ = turnedZ * scale;
    }
    return {turnedX - x, 0, turnedZ - z};
}

}  // namespace native::course
