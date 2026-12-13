#include "starting_signal.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace native::race::signal {
namespace {

using object::Matrix;

constexpr float epsilon = 1.1920929e-7f;
constexpr float turn = 6.2831855f, indexPerRadian = 40.743664f;
constexpr Vec3 up{0, 1, 0};

// The 256-step sine table with quantized first differences, as in the vehicle pose code.
std::array<float, 2> sincosIndex(float index) {
    const auto n = std::abs(index);
    const double angle = (unsigned(n) & 255) * (std::numbers::pi / 128);
    const float phase = n - std::floor(n);
    auto quantize = [](double x) { return float(std::round(x * 1e6) / 1e6); };
    auto mix = [&](double a, double b) { return quantize(a) + phase * quantize(b - a); };
    const auto next = angle + std::numbers::pi / 128;
    const float sine = mix(std::sin(angle), std::sin(next));
    return {index < 0 ? -sine : sine, mix(std::cos(angle), std::cos(next))};
}

// Half cosine ease from 0 to 1 over the unit interval.
float halfCosine(float t) { return (1.f - sincosIndex(128.f * t)[1]) * .5f; }

Vec3 lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }

// Normalizes in place and returns the length; a zero vector stays zero.
float normalize(Vec3& v) {
    const float n = length(v);
    if (n > 0) v = v / n;
    return n;
}

// Keyframe curves of the spin controller. Each segment eases with the type of its later key.
struct Key {
    float value, time;
    bool sine;
};

float sample(std::initializer_list<Key> keys, float time) {
    auto a = keys.begin(), b = a + 1;
    for (; b + 1 != keys.end(); ++a, ++b)
        if (a->time <= time && time < b->time) break;
    const float span = b->time - a->time;
    const float t = std::clamp(time - a->time, 0.f, span) / span;
    const float eased = b->sine ? std::clamp(sincosIndex(indexPerRadian * (1.5707964f * t))[0], 0.f, 1.f) : t;
    return a->value + eased * (b->value - a->value);
}

// Angular speed, sway radius and horizontal scale while appearing and while spinning out.
std::array<float, 3> spinCurves(bool exiting, float time) {
    if (!exiting)
        return {sample({{1, 0, false}, {1, 20, false}}, time), sample({{0, 0, false}, {0, 20, false}}, time),
                sample({{0, 0, false}, {1, 20, true}}, time)};
    return {sample({{0, 0, false}, {.8f, 10, false}}, time),
            sample({{0, 0, false}, {1, 20, false}, {0, 30, false}}, time),
            sample({{1, 0, false}, {1, 20, false}, {0, 30, true}}, time)};
}

Matrix columns(Vec3 x, Vec3 y, Vec3 z, Vec3 t) {
    return {x.x, y.x, z.x, t.x, x.y, y.y, z.y, t.y, x.z, y.z, z.z, t.z};
}

// The horizontal direction from the actor to the kart, and its distance.
std::pair<Vec3, float> facingKart(Vec3 actor, Vec3 kart) {
    Vec3 d = kart - actor;
    d.y = 0;
    const float distance = normalize(d);
    if (dot(d, d) <= epsilon) d = {0, 0, 1};
    return {d, distance};
}

}  // namespace

Clips clips(float gridTick) {
    Clips c;
    const float g = std::max(0.f, gridTick);
    const float start = float(countdownAge);
    if (g <= start) {
        c.waveFrame = std::fmod(g, float(waveLength));
    } else {
        c.waveFrame = start - float(waveLength);
        c.countdownFrame = g - start;
        c.countdownWeight = std::min(1.f, blendRate * (g - start));
    }
    // A lamp change made by update E shows from grid tick E + 1 at frame 1.
    const auto whole = unsigned(g);
    for (unsigned k = 0; k < lampAges.size(); ++k) {
        if (whole < lampAges[k] + 1) break;
        c.lamp = k;
        c.lampFrame = g - float(lampAges[k]);
    }
    return c;
}

Vec3 localOffset(unsigned age) {
    constexpr Vec3 top{0, 2000, 10}, bottom{0, 250, 320}, away{0, 2000, 650};
    if (age < ascentStart) return lerp(top, bottom, halfCosine(float(std::min(age, descentTicks)) / float(descentTicks)));
    return lerp(bottom, away, halfCosine(float(std::min(age - ascentStart, ascentTicks)) / float(ascentTicks)));
}

Vec3 placeOffset(const Kart& kart, Vec3 local) {
    Vec3 heading = kart.direction + kart.forward;
    normalize(heading);
    Vec3 right = cross(up, heading);
    normalize(right);
    if (dot(right, right) <= epsilon) right = {1, 0, 0};
    Vec3 forward = cross(right, up);
    normalize(forward);
    return kart.position + right * local.x + up * local.y + forward * local.z;
}

void Motion::update(unsigned gridTick, const Kart& kart) {
    if (gridTick == 0 || (last && gridTick < *last)) {
        last.reset();
        recent = {};
        if (gridTick == 0) return;
    }
    if (last && gridTick == *last) return;
    const bool first = !last;
    const unsigned age = gridTick - 1;
    if (first) {
        // The countdown state places the actor at its first offset, facing the kart.
        current = {};
        current.previousKart = kart.position;
        current.spinRate = 1;
        current.spinEnd = 20;
        current.spinShown = true;
        current.local = localOffset(age);
        current.position = current.target = placeOffset(kart, current.local);
        const auto [facing, distance] = facingKart(current.position, kart.position);
        current.forward = current.facing = facing;
        current.turnWeight = distance >= 250 ? .08f : .03f;
    }
    last = gridTick;
    auto pose = step(age, kart);
    pose.gridTick = gridTick;
    recent[gridTick % recent.size()] = pose;
}

std::optional<Pose> Motion::at(unsigned gridTick) const {
    const auto& pose = recent[gridTick % recent.size()];
    if (!last || pose.gridTick != gridTick || gridTick == 0) return std::nullopt;
    return pose;
}

Pose Motion::step(unsigned age, const Kart& kart) {
    auto& s = current;
    s.local = localOffset(age);
    s.target = placeOffset(kart, s.local);
    if (age == spinExit) {
        s.spinTime = s.spinAngle = 0;
        s.spinRate = 1;
        s.spinEnd = std::max(s.spinEnd, 30.f);
        s.spinShown = false;
        s.exiting = true;
    }
    const auto [facing, distance] = facingKart(s.position, kart.position);
    s.facing = facing;
    s.turnWeight = distance >= 250 ? .08f : .03f;

    // Follow the target, carrying the kart's motion with a damped vertical share.
    const float gap = std::clamp((std::abs(s.target.y - s.position.y) - 200.f) / 100.f, 0.f, 1.f);
    const float vertical = std::clamp(.4f + gap * .4f, 0.f, 1.f);
    Vec3 carried = kart.position - s.previousKart;
    carried.y = vertical * (kart.position.y - s.previousKart.y);
    const Vec3 toTarget = s.target - carried - s.position;
    Vec3 approach = toTarget;
    approach *= normalize(approach) <= 200 ? .5f : .75f;
    s.followWeight = std::min(1.f, s.followWeight + .02f);
    s.velocity = lerp(approach, toTarget, s.followWeight);
    s.position += carried;

    // Turn toward the kart and sway along the actor's right and up axes.
    s.forward = lerp(s.forward, s.facing, s.turnWeight);
    normalize(s.forward);
    if (dot(s.forward, s.forward) <= epsilon) s.forward = {0, 0, 1};
    Vec3 right = cross(up, s.forward);
    normalize(right);
    Vec3 ahead = cross(right, up);
    normalize(ahead);
    s.sway += .04f;
    s.bob += .08f;
    if (s.sway > turn) s.sway -= turn;
    if (s.bob > turn) s.bob -= turn;
    const Vec3 sway = right * (80.f * sincosIndex(indexPerRadian * s.sway)[1]) +
                      up * (30.f * sincosIndex(indexPerRadian * s.bob)[0]);
    s.position += s.velocity;
    const Vec3 shown = s.position + sway;

    // Lean against the smoothed velocity by shearing the vertical axis.
    s.tilt = lerp(s.tilt, s.velocity, .1f);
    const float speed = std::min(normalize(s.tilt), 20.f);
    s.tilt *= speed;
    Vec3 lean = Vec3{0, 100, 0} - s.tilt * 1.5f;
    const float scale = length(lean) / 100.f;
    normalize(lean);
    lean *= scale;
    if (dot(lean, lean) <= epsilon) lean = up;

    // Spin controller: a wobbling vertical axis and a horizontal scale. At
    // rest it holds identity, or zero once the spin out has finished.
    const bool visible = s.spinShown || s.spinRate != 0;
    Matrix spin{};
    if (s.spinShown) spin = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (s.spinRate != 0) {
        const auto [rate, radius, width] = spinCurves(s.exiting, s.spinTime);
        const float wobble = .2f * radius;
        const auto [sn, cs] = sincosIndex(indexPerRadian * s.spinAngle);
        spin = {width, wobble * cs, 0, 0, 0, 1, 0, 0, 0, wobble * sn, width, 0};
        s.spinAngle += rate;
        if (s.spinAngle > turn) s.spinAngle -= turn;
        s.spinTime += s.spinRate;
        if (s.spinRate > 0 && s.spinTime > s.spinEnd) s.spinRate = 0;
    }
    s.previousKart = kart.position;

    const Matrix shear = columns({1, 0, 0}, lean, {0, 0, 1}, shown);
    const Matrix facingMatrix = columns(right, up, ahead, {0, 40, 0});
    Pose pose;
    // A zero horizontal scale, on the first update, leaves nothing to draw.
    pose.visible = visible && spin[0] != 0;
    pose.world = object::multiply(object::multiply(shear, facingMatrix), spin);
    return pose;
}

}  // namespace native::race::signal
