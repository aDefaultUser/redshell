#include "course_platforms.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

#include "kinoko.hpp"
#include "table_trig.hpp"

namespace native::course {
namespace {
using trig::indexPerRadian;

constexpr float tau = 6.2831854820251465f;

std::int16_t clampPeriod(std::int16_t period) { return period < 2 ? 2 : period; }

// EGG::Mathf::cos of radians.
float cosRadians(float radians) { return trig::cosIndex(indexPerRadian * radians); }

// Value of a crane phase counter at an update, counting from zero. The original compares the
// old value with the period after incrementing, so it runs through period + 1 before zero.
int cyclePhase(int start, int period, unsigned update) {
    const long long last = period + 1;
    long long value = start, n = update;
    if (n == 0) return start;
    if (value >= last) value = 0, --n;
    if (value + n <= last) return int(value + n);
    return int((value + n - last - 1) % (last + 1));
}

// The twisted road's angle in radians at relative position p from -1 to 1 along the road,
// sin(2 pi (t mod 120) / 120 + 4p) shaped by (p - 1)^2 (p + 1)^2, as at 80813F40.
float twist(float p, int t) {
    const float below = p - 1.f, above = 1.f + p;
    const float wave = 4.f * p;
    const float cycle = std::numbers::pi_v<float> * float((t % 120) * 2);
    const float phase = cycle / 120.f + wave;
    const float sine = trig::sinIndex(indexPerRadian * phase);
    return .2f * (above * (above * (below * (below * sine))));
}

// The road's private counter starts at 1000 and counts object updates until the race stage.
int twistTime(const ObjectClock& clock, unsigned updatesSeen) {
    return clock.racing() ? clock.raceTimer : 1000 + int(updatesSeen);
}

}  // namespace

std::optional<Platform> Platform::make(std::uint16_t objectId, Position3 position, Position3 rotationDegrees,
                                       Position3 scale, const std::array<std::uint16_t, 8>& settings) {
    Platform result;
    switch (objectId) {
        case 503: result.type = Kind::volcanoRock; break;
        case 507: result.type = Kind::crane; break;
        case 510: result.type = Kind::twistedWay; break;
        default: return std::nullopt;
    }
    result.start = position;
    result.rotation = rotationDegrees;
    result.size = scale;
    for (unsigned i = 0; i < settings.size(); ++i) result.setting[i] = std::int16_t(settings[i]);
    return result;
}

std::string Platform::collisionFile() const {
    switch (type) {
        case Kind::volcanoRock: return setting[0] == 1 ? "volcanorock2.kcl" : "volcanorock1.kcl";
        case Kind::crane: return "crane.kcl";
        case Kind::twistedWay: return {};
    }
    return {};
}

// The offset in object axes turned by the unscaled makeRT of the route rotation (0x80821640) with
// multVector33, then added to the placement (0x8081A414, 0x807FE7EC).
Position3 Platform::offset(float cosineA, float cosineB, Position3 axisA) const {
    const float amplitudeA = float(setting[2]), amplitudeB = float(setting[5]);
    constexpr Position3 axisB{0, 1, 0};
    Position3 v{};
    for (unsigned i = 0; i < 3; ++i) v[i] = axisA[i] * cosineA * amplitudeA + axisB[i] * cosineB * amplitudeB;
    constexpr float degree = std::numbers::pi_v<float> / 180;  // 0x3C8EFA35, as Obj_construct uses
    const Position3 radians{rotation[0] * degree, rotation[1] * degree, rotation[2] * degree};
    v = ObjectFrame::multVector33(ObjectFrame::makeRT(radians, {}), v);
    return {start[0] + v[0], start[1] + v[1], start[2] + v[2]};
}

// Both move by a cosine along one object axis plus a cosine along Y. The rock follows the race
// timer with its Z sweep offset by setting 3 (8081A414). The crane steps its own two counters
// once per update along X, starting the first at setting 3 (807FE7EC).
Position3 Platform::position(const ObjectClock& clock) const {
    const std::int16_t periodA = clampPeriod(setting[1]), periodB = clampPeriod(setting[4]);
    const float rateA = tau / float(periodA), rateB = tau / float(periodB);
    if (type == Kind::volcanoRock) {
        const int t = clock.raceTimer;
        const float phaseA = float((t + setting[3]) % periodA), phaseB = float(t % periodB);
        return offset(cosRadians(rateA * phaseA), cosRadians(rateB * phaseB), {0, 0, 1});
    }
    if (type == Kind::crane) {
        if (!clock.updates) return start;
        const float phaseA = float(cyclePhase(setting[3], periodA, clock.updates - 1));
        const float phaseB = float(cyclePhase(0, periodB, clock.updates - 1));
        return offset(cosRadians(rateA * phaseA), cosRadians(rateB * phaseB), {1, 0, 0});
    }
    return start;
}

Position3 Platform::movement(const ObjectClock& clock) const {
    if (type == Kind::twistedWay) return {};
    const ObjectClock before{clock.updates ? clock.updates - 1 : 0, std::max(0, clock.raceTimer - 1)};
    const auto now = position(clock), then = position(before);
    return {now[0] - then[0], now[1] - then[1], now[2] - then[2]};
}

// Joint k + 2 sits at p = -1 + (k + 1) / 10. The bone update reads the private counter before
// incrementing it (80813CFC), so before the race it lags the collision query of the same tick by one.
std::array<float, Platform::twistedJoints> Platform::jointDegrees(const ObjectClock& clock) const {
    std::array<float, twistedJoints> result{};
    const int t = twistTime(clock, clock.updates ? clock.updates - 1 : 0);
    for (unsigned i = 1; i <= twistedJoints; ++i) {
        const float p = -1.f + 2.f * float(i + 1) / 20.f;
        result[i - 1] = 180.f * twist(p, t) / std::numbers::pi_v<float>;
    }
    return result;
}

float Platform::roadTwist(float localZ, const ObjectClock& clock) const {
    return clock.racing() ? twist(-localZ / 7500.f, clock.raceTimer) : 0.f;
}

float Platform::postTwist(const ObjectClock& clock) const { return twist(0.f, twistTime(clock, clock.updates)); }

}  // namespace native::course
