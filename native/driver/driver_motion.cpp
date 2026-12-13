#include "driver_motion.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string_view>

#include "skeletal_animation.hpp"

namespace native::driver {

unsigned rideFamily(unsigned vehicleId) {
    if (vehicleId < 18) return 1;
    switch (vehicleId) {
        case 22:
        case 26:
        case 29:
        case 31:
        case 34:
        case 35:
            return 3;
        default:
            return 2;
    }
}

namespace {

using namespace native::skeletal;

constexpr float viewZ = 0.9999999403953552f;
constexpr Matrix camera{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, viewZ, -15 * viewZ};

// Rotation targets advance by half a degree per tick. The model follows
// in quantized steps. On confirmation it turns forward to the starting pose.
float turn(State state) {
    constexpr unsigned cycle = 720;
    auto advance = [](float current, unsigned target) {
        const int distance = int((720.9999f + float(target)) - current) % 720;
        const float next = current + distance / 12.f;
        return next > 719.5f ? 0.f : next;
    };
    const bool chosen = state.chosenAt >= 0 && unsigned(state.chosenAt) <= state.tick;
    const std::uint64_t steps = chosen ? unsigned(state.chosenAt) : state.tick + std::uint64_t{1};
    // Inactive models track the previous target directly. On the first
    // visible tick a newly selected model starts easing from that target.
    std::uint64_t start = std::min<std::uint64_t>(state.vehicleAt, steps);
    float position = start ? float((start - 1) % cycle) : 0;
    // After the initial ease-in, each revolution restarts ten ticks after
    // the target wraps. Skip repeated revolutions for long-running pages.
    if (steps > start + 2 * cycle + 10) {
        start = (steps - 11) / cycle * cycle + 11;
        position = 0;
    }
    for (std::uint64_t i = start; i < steps; i++) position = advance(position, i % cycle);
    if (chosen) {
        for (std::uint64_t i = steps; position && i <= state.tick; i++) {
            const auto next = advance(position, 0);
            if (next == position) break;
            position = next;
        }
    }
    return position;
}

std::array<float, 2> orientation(State state) {
    // Vehicle yaw is indexed through radians, with separate rounded sine
    // and cosine interpolation. Bone rotations use degrees and fused math.
    float yaw = turn(state);
    if (state.fraction > 0) {
        ++state.tick;
        const auto next = turn(state);
        // The turntable always spins forward, including its final snap to zero.
        yaw = std::lerp(yaw, next < yaw ? next + 720.f : next, state.fraction);
    }
    const float radians = (yaw + 90.f) * 2 * std::numbers::pi_v<float> * (1.f / 720);
    const float index = radians * float(128 / std::numbers::pi);
    const double angle = (unsigned(index) & 255) * (std::numbers::pi / 128);
    const float phase = index - std::floor(index);
    auto round = [](double x) { return float(std::round(x * 1e6) / 1e6); };
    auto mix = [&](double a, double b) { return round(a) + phase * round(b - a); };
    const auto next = angle + std::numbers::pi / 128;
    return {mix(std::sin(angle), std::sin(next)), mix(std::cos(angle), std::cos(next))};
}
struct Seat {
    float scale, height, depth;
    explicit Seat(const Selection& selection) {
        // The turntable adds each chassis' height to the rider-specific
        // vertical adjustment stored in the menu's seat table.
        constexpr std::array<float, 36> heights{20, 20, 20, 47, 65, 50, 45, 33, 60, 31, 24, 66, 68, 48, 21, 40, 30, 37,
                                                45, 51, 60, 60, 62, 59, 35, 38, 54, 51, 45, 60, 60, 48, 60, 48, 60, 51};
        constexpr float scales[]{1.3f, 1.2f, 1.1f};
        const auto vehicle = selection.vehicleId, driver = selection.driverId;
        Reader table{selection.displayParams};
        require(vehicle < heights.size() && driver < 48 && table.word(0) == 36 && table.word(4) == 48);
        const auto entry = 8 + 56 * (48 * vehicle + driver);
        scale = vehicle == 5 ? 1.03f : scales[vehicle % 3];
        height = heights[vehicle] + table.real(entry);
        depth = table.real(entry + 4);
    }
};

Name riderClip(const Selection& selection) {
    constexpr Name standard[]{"sdf_bike-wait", "mdf_bike-wait", "ldf_bike-wait"};
    switch (rideFamily(selection.vehicleId)) {
        case 1:
            return "kart-wait";
        case 3:
            return selection.vehicleId % 3 == 1 ? "ma_bike-wait" : "lb_bike-wait";
        default:
            return standard[selection.vehicleId % 3];
    }
}

}  // namespace

struct Motion::Data {
    Skeleton driver, vehicle;
    std::vector<Part> bind;
    Seat seat;
    Clip wait, confirm, ride;
    Eyes eyes, confirmedEyes;
    explicit Data(const Selection& selection)
        : driver(selection.driver.model),
          vehicle(selection.vehicle.model),
          seat(selection),
          wait({selection.driver.brres}, driver.bones, "sel_wait"),
          confirm({selection.driver.brres}, driver.bones, "sel_gut"),
          ride({selection.riderAnimation}, driver.bones, riderClip(selection)),
          eyes({selection.driver.brres}, "sel_wait"),
          confirmedEyes({selection.driver.brres}, "sel_gut") {
        for (const auto& bone : vehicle.bones) bind.push_back(Track({}, 0, bone, 1).sample(0));
    }

    Part part(unsigned i, State state) const {
        if (state.phase == Phase::idle)
            return wait.tracks[i].sample(float((state.tick % wait.duration + 1) % wait.duration) + state.fraction);
        if (state.phase == Phase::ride)
            return ride.tracks[i].sample(
                float(((state.tick - std::min(state.rideAt, state.tick)) % ride.duration + 1) % ride.duration) +
                state.fraction);
        auto first = wait.tracks[i].sample(float(state.priorTicks % wait.duration));
        if ((!state.tick && !state.fraction) || (wait.tracks[i].identity && confirm.tracks[i].identity)) return first;
        auto next = confirm.tracks[i].sample(float(std::min(state.tick, confirm.duration) + 1) + state.fraction);
        if (state.tick >= 10) return next;
        float weight = 0;
        for (unsigned k = 0; k < state.tick; k++) weight += 0.1f;
        if (state.fraction > 0) weight = std::min(1.f, weight + .1f * state.fraction);
        auto result = blend(first, next, weight);
        if (wait.tracks[i].rotationZero && confirm.tracks[i].rotationZero) {
            for (unsigned j = 0; j < 12; j++)
                if (j % 4 != 3) result.local[j] = j % 5 == 0 ? 1.f : 0.f;
        }
        return result;
    }
    Scene sample(State state) const {
        Scene scene;
        Matrix world{1.6f, 0, 0, 0, 0, 1.6f, 0, -150, 0, 0, 1.6f, -1000};
        if (state.phase == Phase::ride) {
            const auto [sine, cosine] = orientation(state);
            const auto [scale, seatY, seatZ] = seat;
            const float s = sine * scale, c = cosine * scale;
            world = {c, 0, s, 0, 0, scale, 0, -185, -s, 0, c, -1000};
            scene.driverFirst = world[0] < 0;
            scene.vehicle = vehicle.pose(world, camera, [&](unsigned i) { return bind[i]; });
            world[3] = sine * (scale * seatZ);
            world[7] += scale * seatY;
            world[11] += cosine * (scale * seatZ);
        }
        scene.eyeTexture =
            state.phase == Phase::confirm ? confirmedEyes.sample(std::min(state.tick, 65535u) + 1) : eyes.sample(0);
        scene.driver = driver.pose(world, camera, [&](unsigned i) { return part(i, state); });
        return scene;
    }
};
Motion::Motion(const Selection& selection) : data(std::make_shared<Data>(selection)) {}
Scene Motion::sample(State state) const { return data->sample(state); }
}  // namespace native::driver
