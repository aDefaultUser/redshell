#include "rider_motion.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>

#include "rider_ik.hpp"
#include "skeletal_animation.hpp"

namespace native::rider {
namespace {

using back::Vector;
using skeletal::Clip;
using skeletal::concat;
using skeletal::Matrix;
using skeletal::Reader;
using skeletal::require;
using skeletal::Skeleton;

constexpr float turn = 2 * std::numbers::pi_v<float>;

Matrix translate(float x, float y, float z) { return {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z}; }

Matrix chassis(const course::DriverState& state) {
    const auto right = skeletal::unit(skeletal::cross(state.up, state.forward));
    const auto forward = skeletal::unit(skeletal::cross(right, state.up));
    Matrix result{};
    for (unsigned i = 0; i < 3; i++) {
        result[4 * i] = right[i];
        result[4 * i + 1] = state.up[i];
        result[4 * i + 2] = forward[i];
        result[4 * i + 3] = state.position[i];
    }
    return result;
}

// Vehicle motion interpolates quantized first differences, unlike bone rotations.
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

Matrix attachment(Reader table, unsigned entry, bool right) {
    constexpr float radians = float(std::numbers::pi / 180);
    float ax = radians * table.real(entry + 12);
    float ay = radians * table.real(entry + 16);
    float az = radians * table.real(entry + 20);
    float tx = table.real(entry);
    if (right) {
        tx = -tx;
        ax = -ax;
        ay = -std::numbers::pi_v<float> - ay;
        az = -az;
    }
    const auto [sx, cx] = sincosIndex(ax * float(128 / std::numbers::pi));
    const auto [sy, cy] = sincosIndex(ay * float(128 / std::numbers::pi));
    const auto [sz, cz] = sincosIndex(az * float(128 / std::numbers::pi));
    return {cy * cz,
            sx * sy * cz - cx * sz,
            cx * cz * sy + sx * sz,
            tx,
            cy * sz,
            cx * cz + sx * sy * sz,
            cx * sz * sy - sx * cz,
            table.real(entry + 4),
            -sy,
            sx * cy,
            cx * cy,
            table.real(entry + 8)};
}

Matrix wheelRotation(float spin, float heading) {
    const auto [s, c] = sincosIndex(spin * float(128 / std::numbers::pi));
    const auto [y, x] = sincosIndex(heading * float(std::numbers::pi / 180) * float(128 / std::numbers::pi));
    return {x, y * s, y * c, 0, 0, c, -s, 0, -y, x * s, x * c, 0};
}

Vector transformPoint(const Matrix& frame, const Vector& point) {
    Vector result{};
    for (unsigned i = 0; i < 3; i++) {
        const auto* row = frame.data() + 4 * i;
        result[i] = std::fma(row[2], point[2], row[0] * point[0]) + (row[1] * point[1] + row[3]);
    }
    return result;
}

struct RigidPart {
    Skeleton skeleton;
    std::vector<skeletal::Part> bind;
    explicit RigidPart(const Mesh& mesh) : skeleton(mesh.model) {
        for (const auto& bone : skeleton.bones) bind.push_back(skeletal::Track({}, 0, bone, 1).sample(0));
    }
    back::Pose pose(const Matrix& world, const Matrix& view, const Clip* clip = nullptr, unsigned tick = 0) const {
        if (clip) {
            const auto frame = float(tick % clip->duration);
            return skeleton.pose(world, view, [&](unsigned i) { return clip->tracks[i].sample(frame); });
        }
        return skeleton.poseWithConstraints(
            world, view, [&](unsigned i) { return bind[i]; }, [](unsigned, Matrix&) {},
            [&](back::Pose& pose) {
                // Pure translations use the vector transform's pairwise sum.
                for (const auto& bone : skeleton.bones) {
                    if (bone.rotation != Vector{} || bone.translation == Vector{}) continue;
                    const auto& parent =
                        bone.parent < 0 ? world : pose.matrices[skeleton.bones[bone.parent].matrix].position;
                    ik::setColumn(pose.matrices[bone.matrix].position, 3, transformPoint(parent, bone.translation));
                }
            });
    }
};

// Each pair of vehicle and driver has 32 quantized controls in the common
// archive. An unset row selects the uncompressed driver-local fallback.
struct Tuning {
    struct Tilt {
        float forward, backward, side;
    };
    std::array<Tilt, 3> tilt;
    float stationaryRoll, restRate{.2f}, riseRate{.02f}, driftDecay{.9f};
    float pivotLow, pivotHigh;
    float rotation, translation;
    Vector impulseScale;
    float sideScale;
    std::array<float, 2> forwardScale, upScale;

    Tuning(const Racer& racer, const Archive& common) {
        const Reader table{common.at("DriverIKParam.bin")}, fallback{racer.ik};
        require(table.word(0) == 33 && table.word(4) == 36 && table.word(8) == 42 && racer.driverId < 42 &&
                racer.vehicleId < 36);
        auto row = 268 + 33 * (42 * racer.vehicleId + racer.driverId);
        const bool encoded = table.byte(row) != 0;
        auto control = [&](unsigned i, unsigned offset) {
            if (!encoded) return fallback.real(offset);
            const float top = table.real(12 + i * 4), bottom = table.real(140 + i * 4);
            const float fraction = float(table.byte(row + 1 + i)) / 255.f;
            return std::trunc(.5f + 100 * (bottom + fraction * (top - bottom))) / 100;
        };
        for (unsigned i = 0; i < 3; i++) {
            auto index = (2 - i) * 3;
            auto offset = 24 + i * 12;
            tilt[i] = {control(index, offset), control(index + 1, offset + 4), control(index + 2, offset + 8)};
        }
        stationaryRoll = control(9, 60);
        pivotLow = control(10, 72);
        pivotHigh = control(11, 76);
        rotation = control(20, 128);
        translation = control(21, 132);
        sideScale = control(24, 148);
        impulseScale = {control(29, 168), control(30, 172), control(31, 176)};
        forwardScale = {control(25, 152), control(26, 156)};
        upScale = {control(27, 160), control(28, 164)};
        if (!encoded) {
            restRate = fallback.real(64);
            riseRate = fallback.real(68);
            driftDecay = fallback.real(84);
        }
    }
};

Matrix axisRotation(Vector axis, float degrees) {
    const auto radians = (degrees * (256.f / 360.f)) * float(std::numbers::pi / 128);
    const float c = static_cast<float>(std::cos(double(radians)));
    const float s = static_cast<float>(std::sin(double(radians)));
    const auto [x, y, z] = skeletal::unit(axis);
    const float u = x * (1 - c), v = y * (1 - c), w = z * (1 - c);
    return {u * x + c,     std::fma(-z, s, u * y), u * z + y * s, 0, std::fma(z, s, u * y), v * y + c, v * z - x * s, 0,
            u * z - y * s, v * z + x * s,          w * z + c,     0};
}

// Linkages build an orthonormal frame along a moving hub. The part solver
// rounds each cross-product term separately, unlike the skinning solver.
Vector perpendicular(Vector a, Vector b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

float normalize(Vector& v) {
    using namespace course::math;
    const float length = root(dot(v, v));
    if (length > 0) v = v * (1.f / length);
    return length;
}

Matrix armPose(Matrix mount, const Vector& hub, bool mirror, bool right) {
    using namespace course::math;
    Vector x = hub - ik::column(mount, 3);
    if (right) x = x * -1.f;
    if (normalize(x) == 0) return mount;
    auto z = perpendicular(x, ik::column(mount, 1));
    normalize(z);
    auto y = perpendicular(z, x);
    normalize(y);
    ik::setColumn(mount, 0, mirror ? x * -1.f : x);
    ik::setColumn(mount, 1, y);
    ik::setColumn(mount, 2, mirror ? z * -1.f : z);
    return mount;
}

Matrix swingPose(Matrix mount, const Vector& hub) {
    using namespace course::math;
    auto z = ik::column(mount, 3) - hub;
    if (normalize(z) == 0) return mount;
    auto x = perpendicular(ik::column(mount, 1), z);
    normalize(x);
    auto y = perpendicular(z, x);
    normalize(y);
    ik::setColumn(mount, 0, x);
    ik::setColumn(mount, 1, y);
    ik::setColumn(mount, 2, z);
    return mount;
}

struct Shock {
    Vector mount{};
    float inset{}, inverseLength{};

    Matrix pose(const Matrix& world, Vector hub, bool mirror) const {
        using namespace course::math;
        const float side = mirror ? -1.f : 1.f;
        hub = hub + ik::column(world, 0) * (side * inset);
        auto result = concat(world, translate(side * mount[0], mount[1], mount[2]));
        if (inset) ik::setColumn(result, 3, transformPoint(world, {side * mount[0], mount[1], mount[2]}));
        Vector y = ik::column(result, 3) - hub;
        const auto length = normalize(y);
        if (length == 0) return result;
        auto x = perpendicular(y, ik::column(world, 2));
        normalize(x);
        auto z = perpendicular(x, y);
        normalize(z);
        ik::setColumn(result, 0, x * side);
        ik::setColumn(result, 1, y * (length * inverseLength));
        ik::setColumn(result, 2, z * side);
        return result;
    }
};

struct Parameters {
    Tuning tuning;
    bool bike, fixedFork, insideDrift;
    course::KartGeometry geometry;
    unsigned increment;
    float amplitude, minSpeed, maxSpeed;
    Vector rearScale{1, 1, 1};
    Matrix seat, handle{};
    std::array<Matrix, 4> arms{};
    std::array<Shock, 2> shocks{};
    std::array<Matrix, 4> anchors;
    Parameters(const Racer& racer, const Archive& common)
        : tuning(racer, common),
          bike(racer.vehicleId >= 18),
          fixedFork(racer.vehicleId == 27),
          insideDrift(Reader{common.at("kartParam.bin")}.word(8 + 396 * racer.vehicleId) == 2),
          geometry(common.at("bsp/" + std::string(driver::vehicleStem(racer.vehicleId)) + ".bsp"),
                   common.at("bikePartsDispParam.bin"), racer.vehicleId, common.at("kartParam.bin")) {
        const auto id = racer.vehicleId;
        const Reader bsp{common.at("bsp/" + std::string(driver::vehicleStem(id)) + ".bsp")};
        const Reader seats{common.at("kartDriverDispParam.bin")};
        const Reader parts{common.at(bike ? "bikePartsDispParam.bin" : "kartPartsDispParam.bin")};
        require(id < 36 && racer.driverId < 48 && seats.word(0) == 36 && seats.word(4) == 48 && parts.word(0) == 18);
        increment = bsp.half(0x258);
        amplitude = bsp.real(0x254);
        const auto offset = 8 + 56 * (48 * id + racer.driverId);
        seat = translate(0, seats.real(offset), seats.real(offset + 4));
        for (unsigned i = 0; i < 4; i++) anchors[i] = attachment(seats, offset + (i < 2 ? 8 : 32), i % 2);
        const auto base = 4 + (bike ? 176 : 336) * (id % 18);
        maxSpeed = parts.real(base + 4);
        minSpeed = parts.real(base + 8);
        require(minSpeed <= 0 && maxSpeed >= 0);
        auto position = [&](unsigned p) { return Vector{parts.real(p), parts.real(p + 4), parts.real(p + 8)}; };
        if (bike) {
            handle = attachment(parts, base + 12, false);
            arms[2] = attachment(parts, base + 36, false);
            shocks[1] = {position(base + 60), 0, parts.real(base + 84)};
        } else {
            rearScale = position(base + 60);
            for (unsigned i = 0; i < 4; i++) {
                auto [x, y, z] = position(base + 72 + 24 * (i / 2));
                arms[i] = translate(i % 2 ? -x : x, y, z);
            }
            for (unsigned i = 0; i < 2; i++) {
                const auto p = base + 168 + 20 * i;
                shocks[i] = {position(p), parts.real(p + 12), parts.real(p + 16)};
            }
        }
    }
};

enum class Action { drive, wait, rev, driftLeft, driftRight };

struct Tick {
    unsigned phase{}, idle{}, elapsed{}, held{}, engineFrame{1};
    bool dash{};
    float charge{}, speed{}, heading{}, nextHeading{}, lean{}, limit{1}, weight{1}, blendStep{}, stick1{}, stick2{};
    std::array<float, 4> spin{};
    bool throttle{}, wheel{};
    Action current{Action::drive}, previous{Action::drive};
    float frame{15}, previousFrame{15};

    void update(const course::DriverState& driver, const course::DriverInput& input, const Parameters& params) {
        if (params.bike && !elapsed) {
            idle = 20;
            frame = 1;
        }
        if (dash != driver.boosting) {
            dash = driver.boosting;
            engineFrame = 1;
        }
        ++engineFrame;
        phase = (phase + params.increment) & 0xffff;
        float desired = driver.speed, response = .3f;
        if (!input.racing) {
            if (input.accelerate)
                charge = std::min(1.f, charge + (.02f - (.02f - .002f) * charge));
            else
                charge *= .96f;
            desired = input.accelerate ? charge * 10 : 0;
            if (!input.accelerate) response = .7f;
        } else if (input.accelerate && driver.wallContact && std::abs(desired) < 5) {
            desired = 5;
        }
        speed += (desired - speed) * response;
        wheel = input.wheel;
        const auto raw = std::clamp(input.steering, -1.f, 1.f);
        const auto stick = input.wheel ? (4 * raw + 2 * stick1 + stick2) / 7 : raw;
        stick2 = stick1;
        stick1 = raw;
        held = std::abs(stick) > .85f && (params.bike ? driver.speedRatio >= .55f : driver.speed > 35)
                   ? std::min(held + 1, 12u)
                   : 0;
        const bool drifting = held == 12;

        const bool waiting = idle >= 20 && std::abs(lean) < .1f && stick == 0;
        idle = stick == 0 ? std::min(20u, idle + 1) : 0;
        auto action = waiting ? Action::wait : Action::drive;
        if (waiting && input.accelerate && params.bike) action = Action::rev;
        if (drifting) action = stick > 0 ? Action::driftRight : Action::driftLeft;
        weight = std::min(1.f, weight + blendStep);
        if (weight >= 1 && (action != current || (waiting && input.accelerate != throttle))) {
            previous = current;
            previousFrame = frame;
            current = action;
            blendStep = drifting && !params.bike ? .05f : waiting && !input.accelerate ? .07f : .1f;
            elapsed = 1;
            weight = 0;
            throttle = input.accelerate;
        } else {
            ++elapsed;
        }

        // The driver leans immediately. The front axle receives the previous
        // tick's steering angle and follows a separate slew limit in a drift.
        const auto centered = lean * .9f;
        lean = centered + (std::abs(stick) > .2f ? std::copysign(.1f, stick) : 0.f);
        limit += (std::abs(stick) - limit) * .1f;
        if (std::abs(centered) > limit) {
            if (std::abs(lean) > limit) lean -= std::copysign(.1f, lean);
        } else {
            lean = std::clamp(lean, -limit, limit);
        }
        heading = driver.hasHandlebarYaw ? driver.handlebarYaw : nextHeading;
        const bool inside = params.insideDrift || input.wheel;
        const float rate = params.bike ? (drifting ? (inside ? 5.f : 20.f) : 15.f) : (drifting ? 30.f : 20.f);
        float target = -lean * rate;
        if (drifting) target -= std::copysign(params.bike && !inside ? 10.f : 5.f, stick);
        nextHeading = std::clamp(target, heading - .1f * rate, heading + .1f * rate);
        frame = (current == Action::wait || current == Action::rev) ? float(elapsed) : 15 - lean * 15;
    }
};

struct Rig {
    // The neutral drive pose calibrates contact offsets against the mounts.
    struct Limb {
        int upper{-1}, lower{-1}, tip{-1};
        Matrix offset{};
        float knee{};
    };
    std::array<Limb, 4> limbs;
    std::array<unsigned, 3> bones{};
    std::array<std::vector<ik::Key>, 3> idle;
    Vector center{};
    unsigned period{};
    using Grip = std::array<ik::Key, 2>;
    std::array<std::array<Grip, 16>, 3> grips;
    bool active{};

    Rig(const Skeleton& driver, const std::map<Action, Clip>& clips, const Parameters& parameters) {
        const auto id = translate(0, 0, 0);
        const auto& drive = clips.at(Action::drive);
        const auto neutral = driver.pose(id, id, [&](unsigned i) { return drive.tracks[i].sample(15); });
        const std::string_view tips[]{"wrist_l1", "wrist_r1", "ankle_l1", "ankle_r1"};
        for (unsigned i = 0; i < 4; i++) {
            auto& limb = limbs[i];
            for (const auto& bone : driver.bones) {
                if (bone.name != tips[i] || bone.parent < 0) continue;
                const auto& lower = driver.bones[bone.parent];
                if (lower.parent < 0) continue;
                limb.tip = static_cast<int>(bone.matrix);
                limb.lower = static_cast<int>(lower.matrix);
                limb.upper = static_cast<int>(driver.bones[lower.parent].matrix);
                auto anchor = parameters.anchors[i];
                const auto bounce = sincosIndex(float(parameters.increment) / 256)[0] * parameters.amplitude;
                auto base = translate(0, bounce, 0);
                if (i < 2 && parameters.bike) base = concat(base, parameters.handle);
                anchor = concat(base, anchor);
                limb.offset = concat(ik::inverse(anchor), concat(parameters.seat, neutral.matrices[limb.tip].position));
                if (i >= 2) limb.knee = neutral.matrices[limb.lower].position[3];
                active = true;
            }
        }
        if (limbs[2].tip >= 0 && limbs[3].tip >= 0) {
            const auto left = ik::column(neutral.matrices[limbs[2].tip].position, 3);
            const auto right = ik::column(neutral.matrices[limbs[3].tip].position, 3);
            for (unsigned i = 0; i < 3; i++) center[i] = .5f * (left[i] + right[i]);
        }
        const std::string_view names[]{"skl_root", "spin", "face_1"};
        for (unsigned i = 0; i < 3; i++) {
            auto& index = bones[i];
            index = 0;
            while (index < driver.bones.size() && driver.bones[index].name != names[i]) ++index;
            if (index == driver.bones.size() || !clips.contains(Action::wait)) continue;
            const auto& clip = clips.at(Action::wait);
            period = clip.duration;
            require(period <= 4096);
            const auto& track = clip.tracks[index];
            const auto base = ik::inverse(track.sample(0).local);
            const auto& tuning = parameters.tuning;
            idle[i].reserve(period);
            for (unsigned frame = 0; frame < period; frame++) {
                ik::Key k(concat(base, track.sample(float(frame)).local));
                for (auto& q : k.q) q *= tuning.rotation;
                k.q[3] += 1 - tuning.rotation;
                k.normalize();
                for (auto& t : k.t) t *= tuning.translation;
                idle[i].push_back(k);
            }
        }
        if (!active || parameters.bike) return;
        for (unsigned track = 0; track < 3; ++track) {
            const auto key = track == 0 ? Action::drive : track == 1 ? Action::driftLeft : Action::driftRight;
            const auto& clip = clips.contains(key) ? clips.at(key) : drive;
            for (unsigned i = 0; i < 16; i++) {
                const auto anim = driver.pose(id, id, [&](unsigned j) { return clip.tracks[j].sample(float(i * 2)); });
                for (unsigned side = 0; side < 2; side++) {
                    const auto& limb = limbs[side];
                    if (limb.tip < 0) continue;
                    auto& grip = grips[track][i][side];
                    grip = ik::Key(concat(anim.matrices[limb.tip].position, ik::inverse(limb.offset)));
                    if (i) grip.match(grips[track][i - 1][side]);
                }
            }
        }
    }

    Grip grip(float steering, unsigned track) const {
        const auto frame = std::clamp(15 * (steering - 1) / -2, 0.f, 15.f);
        const unsigned from = std::min(unsigned(frame), 14u);
        Grip result;
        for (unsigned i = 0; i < 2; i++)
            result[i] = ik::mix(grips[track][from][i], grips[track][from + 1][i], frame - float(from));
        return result;
    }
};

// The rider behaves as four connected masses with independent horizontal,
// vertical and fore-aft response. Short impulses excite the chain on impact.
struct Impact {
    static constexpr std::array<Vector, 4> damping{
        {{.96f, .95f, .95f}, {.96f, 0, .95f}, {.96f, 0, .95f}, {.99f, 0, .98f}}};
    static constexpr std::array<Vector, 4> stiffness{
        {{.5f, .1f, .3f}, {.3f, .01f, .3f}, {.1f, .01f, .15f}, {3, .01f, .1f}}};
    static constexpr std::array<Vector, 4> mobility{
        {{1, .6f, .1f}, {.15f, .15f, .5f}, {1.5f, 1.5f, 1.5f}, {6, 6, 1.5f}}};
    static constexpr Vector seatTether{-.7f, -.3f, -1}, headTether{-.3f, -.1f, -.01f};
    enum Pulse { landing, front, side, bikeSide, bump, bikeBump };
    static constexpr int pulses[6][18]{{-23, -66, 29, 63, 45, 8, -40, 14, -9, -3, -1},
                                       {64, 90, 51, -8, -68, -48, -15, 11, 8, -4, -11, -7, -4, -1},
                                       {35, 51, 32, -3, -24, -36, -36, -31, -22, -14, -7, 2, 8, 12, 15, 7},
                                       {22, -3, -25, -40, -42, -36, -25, -14, 1, 16, 20, 17, 13, 5, -4, -8, -5, -2},
                                       {14, 28, 29, 16, 1, -16, -24, -29, -27, -21, -16, -10, -6, -2, -2, -1},
                                       {13, -15, -32, -40, -40, -28, -14, 0, 12, 19, 21, 15, 7, -2, -8, -9, -7, -2}};
    std::array<Vector, 4> displacement{}, velocity{};
    std::array<float, 3> pitch{}, roll{}, pitchScale{}, rollScale{};
    Matrix lastSeat{};

    float lastRatio{}, magnitude{};
    unsigned age{60}, airtime{};
    Pulse pulse{};

    void trigger(Pulse kind, float force) {
        if (age < 6) return;
        pulse = kind;
        magnitude = force;
        age = 0;
    }
    void update(const course::DriverState& state, const course::DriverInput& input, const Matrix& seat, bool bike) {
        using namespace course::math;
        if (squared(state.wallImpact) > 0) {
            const auto hit = state.wallImpact;
            const auto x = dot(ik::column(lastSeat, 0), hit);
            const auto z = dot(ik::column(lastSeat, 2), hit);
            if (z > 1.2f * std::abs(x)) {
                trigger(front, std::clamp(.5f + .42f * (lastRatio - .5f) / .5f, .5f, .92f));
            } else {
                const auto strength = std::clamp(.35f + .45f * (lastRatio - .35f) / .65f, .35f, .8f);
                const auto alignment =
                    std::clamp(.8f + project(skeletal::unit(hit), state.travelDirection) * .2f, .8f, 1.f);
                trigger(bike ? bikeSide : side, strength * alignment * (x > 0 ? 1.f : -1.f));
            }
        }
        if (state.kartImpactSide != 0) {
            auto force = std::clamp(.3f + .5f * (state.speedRatio - .5f) / .5f, .3f, .8f);
            trigger(bike ? bikeBump : bump, state.kartImpactSide > 0 ? -force : force);
        }
        if (state.airborne)
            ++airtime;
        else {
            if (airtime && (input.racing || bike)) trigger(landing, std::min(1.8f, .8f + .99999994f * airtime / 90));
            airtime = 0;
        }
        lastRatio = state.speedRatio;
        lastSeat = seat;
        if (age < 60) ++age;
        if (age >= 60) {
            for (unsigned i = 0; i < 3; i++) {
                pitch[i] *= .9f;
                roll[i] *= .9f;
            }
            return;
        }
        const int amplitude = age <= 18 ? pulses[pulse][age - 1] : 0;
        const float force = (.01f * (5.f * amplitude)) * magnitude;
        const unsigned axis = pulse == landing ? 1 : pulse == front ? 2 : 0;
        for (unsigned step = 0; step < 4; step++) {
            for (unsigned i = 0; i < 4; i++) {
                for (unsigned j = 0; j < 3; j++) {
                    auto& position = displacement[i][j];
                    auto& speed = velocity[i][j];
                    const auto left = i ? displacement[i - 1][j] - position : seatTether[j] * position;
                    const auto right = i < 3 ? displacement[i + 1][j] - position : headTether[j] * position;
                    const auto k = 8 * stiffness[i][j];
                    float acceleration = (k * left + k * right) * (.2f * mobility[i][j]);
                    if (j == axis && ((i == 0 && j == 1) || ((i == 1 || i == 2) && j == 0) || (i == 3 && j == 2)))
                        acceleration += force;
                    speed = (speed + acceleration * .25f) * damping[i][j];
                    position += speed * .25f;
                }
            }
        }
        for (unsigned i = 0; i < 3; i++) {
            pitch[i] = angle(displacement[i + 1][2] - displacement[i][2]) * pitchScale[i];
            roll[i] = angle(displacement[i][0] - displacement[i + 1][0]) * rollScale[i];
        }
    }

    static float angle(float distance) {
        const bool reverse = std::abs(distance) > 40;
        const float n = 32 * (reverse ? 40 / std::abs(distance) : std::abs(distance) / 40);
        const auto i = std::floor(n);
        const double a = std::atan(i / 32.) * (128 / std::numbers::pi);
        const double b = std::atan((i + 1) / 32.) * (128 / std::numbers::pi);
        const float value = float(a) + float(b - a) * (n - i);
        return std::copysign(reverse ? 64 - value : value, distance) * 1.40625f;
    }
    void observe(const Matrix& m, unsigned i, const Matrix& seat, const Tuning& controls) {
        using namespace course::math;
        auto projection = [&](unsigned a, unsigned b) {
            return project(skeletal::unit(ik::column(m, a)), skeletal::unit(ik::column(seat, b)));
        };
        const auto forward = projection(i == 2 ? 0 : 1, 2);
        pitchScale[i] = forward * controls.impulseScale[forward > 0 ? 1 : 2];
        rollScale[i] = projection(2, 0) * controls.impulseScale[0];
    }
    Vector offset(const Matrix& seat, const Tuning& controls) const {
        const auto [x, y, z] = displacement[0];
        const Vector local{x * controls.sideScale, y * controls.upScale[y > 0 ? 0 : 1],
                           z * controls.forwardScale[z > 0 ? 0 : 1]};
        Vector result{};
        for (unsigned i = 0; i < 3; i++)
            result[i] = course::math::dot({seat[4 * i], seat[4 * i + 1], seat[4 * i + 2]}, local);
        return result;
    }
};

struct Posture {
    Impact impact;
    std::array<float, 3> pitch{}, roll{};
    float rate{}, torsoRate{};
    unsigned overlay{};
    bool active{};

    void update(const Tuning& controls, const Tick& tick, const Matrix& seat) {
        const bool drift = tick.current == Action::driftRight || tick.current == Action::driftLeft;
        const bool waiting = tick.current == Action::wait && !tick.throttle;
        auto smooth = [&](float n) { return waiting ? controls.restRate : std::min(1.f, n + controls.riseRate); };
        rate = drift ? 0 : smooth(rate);
        torsoRate = smooth(torsoRate);
        const auto forward = seat[6] * float(180 / std::numbers::pi);
        const auto side = -seat[4] * float(180 / std::numbers::pi);
        for (unsigned i = 0; i < 3; ++i) {
            if (i == 0 && drift) {
                pitch[i] *= controls.driftDecay;
                roll[i] *= controls.driftDecay;
                continue;
            }
            const auto& t = controls.tilt[i];
            const auto strength = i ? torsoRate : rate;
            pitch[i] += strength * (forward * (forward > 0 ? t.forward : t.backward) - pitch[i]);
            roll[i] += strength * (side * t.side - roll[i]);
        }
        if (overlay == 0) active = tick.current == Action::drive;
    }

    void apply(unsigned bone, Matrix& m, const Rig& rig, const Matrix& seat, float pivotRatio, const Tuning& tuning) {
        using namespace course::math;
        for (unsigned i = 0; i < 3; i++) {
            if (bone != rig.bones[i]) continue;
            if (active && !rig.idle[i].empty()) m = concat(m, rig.idle[i][overlay].matrix());
            const auto pos = ik::column(m, 3);
            auto restore = pos;
            if (i == 0) {
                Vector pivot{};
                for (unsigned j = 0; j < 3; j++) {
                    const auto k = 4 * j;
                    pivot[j] = std::fma(seat[k + 2], rig.center[2], seat[k] * rig.center[0]) +
                               std::fma(seat[k + 3], 1.f, seat[k + 1] * rig.center[1]);
                }
                const auto radius = pos - pivot;
                restore = pivot + radius * (1 - pivotRatio);
                ik::setColumn(m, 3, radius * pivotRatio);
            }
            if (i == 2) impact.observe(m, i, seat, tuning);
            auto z = roll[i] + impact.roll[i], x = pitch[i] + impact.pitch[i];
            if (z != 0) m = concat(axisRotation(ik::column(seat, 2), z), m);
            // Roll moves the hips around the pedal pivot. Pitch rotates in place.
            if (i == 0) restore = restore + ik::column(m, 3);
            if (x != 0) m = concat(axisRotation(ik::column(seat, 0), x), m);
            if (i != 2) impact.observe(m, i, seat, tuning);
            ik::setColumn(m, 3, i == 0 ? restore + impact.offset(seat, tuning) : restore);
        }
    }
};

struct Contact {
    std::array<float, 4> weight{};
    unsigned gripTrack{0};
    float gripWeight{1};
    Rig::Grip hands;
    float twist{};

    void apply(back::Pose& pose, const Rig& rig, const Parameters& params, const Tick& tick, const Matrix& world,
               const Matrix& seat, const Matrix& handle, const course::DriverInput& input) {
        if (!rig.active) return;
        if (params.bike) {
            if (tick.current == Action::rev)
                twist += .14f * ((input.racing ? -.25f : .25f) - twist);
            else
                twist *= .86f;
        }
        if (!params.bike) {
            const unsigned track = tick.held == 12 ? (tick.lean > 0 ? 2 : 1) : 0;
            if (track != gripTrack) {
                gripTrack = track;
                gripWeight = .07f;
            }
            const auto next = rig.grip(tick.lean, track);
            if (gripWeight >= 1)
                hands = next;
            else {
                for (unsigned i = 0; i < 2; i++) hands[i] = ik::mix(hands[i], next[i], gripWeight);
                gripWeight += .07f;
            }
        }
        for (unsigned i = 0; i < 4; ++i) {
            const auto& limb = rig.limbs[i];
            if (limb.tip < 0) continue;
            const auto release = [&](Action action) {
                if (i < 2) return false;
                if (action == Action::driftLeft) return tick.wheel || i == 2;
                if (action == Action::driftRight) return tick.wheel || i == 3;
                return false;
            };
            const bool lifted = release(tick.current);
            const bool recovering = tick.weight < 1 && release(tick.previous);
            weight[i] = std::clamp(weight[i] + (lifted || recovering ? -.15f : .1f), 0.f, 1.f);
            // In a one-foot drift the free ankle follows its clip but the
            // knee remains constrained until the drift pose finishes.
            if (!weight[i] && !(lifted && !tick.wheel)) continue;
            auto anchor = i < 2 && !params.bike ? concat(seat, hands[i].matrix())
                                                : concat(i < 2 ? handle : world, params.anchors[i]);
            auto& tip = pose.matrices[limb.tip].position;
            const auto original = tip;
            if (weight[i]) tip = ik::contact(original, anchor, limb.offset, i < 2, weight[i], i == 1 ? twist : 0.f);
            ik::reach(pose.matrices[limb.upper].position, pose.matrices[limb.lower].position, original, tip, seat,
                      limb.knee);
        }
    }
};

}  // namespace

struct Motion::Data {
    Parameters parameters;
    Skeleton driver;
    std::map<std::string, RigidPart> vehicle;
    std::map<Action, Clip> clips;
    std::optional<RigidPart> hair;
    std::optional<Clip> engine, boost;
    skeletal::Eyes eyes;
    Tick tick;
    std::optional<Rig> rig;
    Contact contact;
    Posture posture;

    explicit Data(const Racer& racer, const Archive& common)
        : parameters(racer, common), driver(racer.driver.meshes.at("model").model), eyes({racer.driver.brres}, "wink") {
        tick.phase = parameters.increment;
        for (const auto& [name, mesh] : racer.vehicle.meshes)
            if (name != "shadow") vehicle.try_emplace(name, mesh);
        if (racer.driver.meshes.contains("hair")) hair.emplace(racer.driver.meshes.at("hair"));
        const Reader kart{racer.vehicle.brres};
        const auto animations = kart.lookup(kart.half(12) + 8, "AnmChr(NW4R)");
        // Some custom karts carry an empty shake clip. Keep their bind pose.
        auto bodyClip = [&](std::optional<Clip>& target, const char* name) {
            const auto clip = animations ? kart.lookup(animations, name) : 0;
            if (clip && kart.half(clip + 32)) target.emplace(kart, vehicle.at("body").skeleton.bones, name);
        };
        bodyClip(engine, "shake");
        bodyClip(boost, "dash");
        const Reader src{racer.driver.brres};
        const auto group = src.lookup(src.half(12) + 8, "AnmChr(NW4R)");
        const auto add = [&](Action key, const char* name) {
            if (group && !src.lookup(group, name)) return;
            clips.try_emplace(key, src, driver.bones, name);
        };
        add(Action::drive, "drive");
        add(Action::wait, "wait");
        if (parameters.bike) add(Action::rev, "wait2");
        add(Action::driftLeft, "drift_l");
        add(Action::driftRight, "drift_r");
        require(clips.contains(Action::drive));
        rig.emplace(driver, clips, parameters);
    }

    skeletal::Part sample(unsigned bone) const {
        auto pose = [&](Action key, float frame) {
            const auto& clip = clips.at(clips.contains(key) ? key : Action::drive);
            if (key == Action::wait || key == Action::rev) frame = std::fmod(frame, float(clip.duration));
            return clip.tracks[bone].sample(frame);
        };
        if (tick.weight == 0) return pose(tick.previous, tick.previousFrame);
        auto current = pose(tick.current, tick.frame);
        if (tick.weight >= 1) return current;
        return skeletal::blend(pose(tick.previous, tick.previousFrame), current, tick.weight);
    }

    Scene advance(const course::DriverState& state, const course::DriverInput& input, const Matrix& view,
                  const Matrix& body, const std::array<course::WheelState, 4>* wheels) {
        tick.update(state, input, parameters);
        Scene scene;
        scene.parts.reserve(vehicle.size() + 10);
        const float bounce = sincosIndex(float(tick.phase) / 256)[0] * parameters.amplitude;
        const auto world = concat(body, translate(0, bounce, 0));
        auto draw = [&](const std::string& name, const Matrix& model) {
            scene.parts.push_back({false, name, vehicle.at(name).pose(model, view)});
        };
        const auto& activeEngine = tick.dash && boost ? boost : engine;
        scene.parts.push_back(
            {false, "body",
             vehicle.at("body").pose(world, view, activeEngine ? &*activeEngine : nullptr, tick.engineFrame)});
        Matrix handle{};
        if (parameters.bike) {
            handle = concat(concat(world, parameters.handle), wheelRotation(0, tick.heading));
            draw("handle", handle);
        }
        const bool commonArm = vehicle.contains("arm_fr") && !vehicle.contains("arm_fl");
        std::array<course::WheelState, 4> resting{};
        if (!wheels) {
            for (const unsigned i : parameters.geometry.activeHubs()) {
                const auto mount = parameters.bike && !parameters.fixedFork && i == 0
                                       ? concat(concat(body, parameters.handle), wheelRotation(0, tick.heading))
                                       : body;
                resting[i].reset(parameters.geometry.wheels[i], mount);
            }
            wheels = &resting;
        }
        if (parameters.bike) {
            if (vehicle.contains("swingarm"))
                draw("swingarm", swingPose(concat(world, parameters.arms[2]), (*wheels)[2].center));
            if (vehicle.contains("f_sus")) {
                auto fork = handle;
                ik::setColumn(fork, 3, (*wheels)[0].center);
                draw("f_sus", fork);
            }
            if (vehicle.contains("r_sus")) draw("r_sus", parameters.shocks[1].pose(world, (*wheels)[2].center, false));
        } else {
            if (vehicle.contains("arm_fr")) {
                static constexpr const char* names[]{"arm_fl", "arm_fr", "arm_rl", "arm_rr"};
                for (const unsigned i : parameters.geometry.activeHubs()) {
                    const auto mount = concat(world, parameters.arms[i]);
                    const auto arm = armPose(mount, (*wheels)[i].center, commonArm && !(i % 2), i % 2);
                    draw(commonArm ? "arm_fr" : names[i], arm);
                }
            }
            if (vehicle.contains("sus_fr"))
                for (const unsigned i : parameters.geometry.activeHubs())
                    draw("sus_fr", parameters.shocks[i / 2].pose(world, (*wheels)[i].center, !(i % 2)));
        }
        const float speed = std::clamp(tick.speed, parameters.minSpeed, parameters.maxSpeed);
        for (const unsigned i : parameters.geometry.activeHubs()) {
            const bool rear = i >= 2;
            const auto& geometry = parameters.geometry.wheels[i];
            const auto& hub = (*wheels)[i];
            float& spin = tick.spin[i];
            spin += speed / (hub.tireRadius > 0 ? hub.tireRadius : geometry.radius);
            if (spin > turn) spin -= turn;
            if (spin < -turn) spin += turn;
            const bool fork = parameters.bike && !parameters.fixedFork && !rear;
            auto wheel = concat(fork ? handle : body, wheelRotation(spin, rear || fork ? 0 : tick.heading));
            for (unsigned row = 0; row < 12; row += 4) {
                wheel[row + 3] = hub.center[row / 4];
                if (rear && !parameters.bike) {
                    wheel[row + 3] += body[row + 1];
                    for (unsigned k = 0; k < 3; k++) wheel[row + k] *= parameters.rearScale[k];
                }
            }
            static constexpr const char* names[]{"tire_fl", "tire_fr", "tire_rl", "tire_rr"};
            const char* name = parameters.bike ? (rear ? "tire_r" : "tire_f") : names[i];
            if (!vehicle.contains(name)) name = names[i % 2];
            // The three-wheel kart's single front tire is its right one, drawn at the center hub.
            if (!vehicle.contains(name) && i == 0) name = names[1];
            if (vehicle.contains(name)) draw(name, wheel);
        }
        const auto seat = concat(world, parameters.seat);
        const auto& tuning = parameters.tuning;
        posture.update(tuning, tick, seat);
        posture.impact.update(state, input, seat, parameters.bike);
        const float gain =
            std::clamp(tuning.pivotLow + (tuning.pivotHigh - tuning.pivotLow) * (state.speedRatio - .8f) / (.5f - .8f),
                       std::min(tuning.pivotLow, tuning.pivotHigh), std::max(tuning.pivotLow, tuning.pivotHigh));
        auto pose = driver.poseWithConstraints(
            seat, view, [&](unsigned i) { return sample(i); },
            [&](unsigned i, Matrix& joint) { posture.apply(i, joint, *rig, seat, gain, tuning); },
            [&](back::Pose& pose) {
                contact.apply(pose, *rig, parameters, tick, world, seat, handle, input);
                if (hair && rig->bones[2] < driver.bones.size()) {
                    const auto& head = pose.matrices[driver.bones[rig->bones[2]].matrix].position;
                    scene.parts.push_back({true, "hair", hair->pose(head, view)});
                }
            });
        if (posture.active && rig->period) posture.overlay = (posture.overlay + 1) % rig->period;
        scene.parts.push_back({true, "model", std::move(pose)});
        scene.eyeTexture = eyes.sample(0);
        return scene;
    }
};

Motion::Motion(const Racer& racer, const Archive& common) : data(std::make_unique<Data>(racer, common)) {}
Motion::~Motion() = default;
Motion::Motion(Motion&&) noexcept = default;
Motion& Motion::operator=(Motion&&) noexcept = default;
void Motion::reset() {
    data->tick = {};
    data->contact = {};
    data->posture = {};
    data->tick.phase = data->parameters.increment;
}
Scene Motion::advance(const course::DriverState& driver, const course::DriverInput& input, const course::View& camera,
                      const course::Transform3* body, const std::array<course::WheelState, 4>* wheels) {
    return data->advance(driver, input, camera.view, body ? *body : chassis(driver), wheels);
}
}  // namespace native::rider
