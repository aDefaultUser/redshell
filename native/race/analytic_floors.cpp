#include "analytic_floors.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "course_physics.hpp"
#include "physics_math.hpp"
#include "table_trig.hpp"

namespace native::course {
namespace {

using trig::cosIndex, trig::sinCosIndex, trig::sinIndex;

constexpr float pi = std::numbers::pi_v<float>, toIndex = 128 / std::numbers::pi_v<float>;

// The frame counter passes through a single-precision conversion before use.
std::int32_t counted(std::int32_t counter) { return std::int32_t(float(std::uint32_t(counter))); }

// Deeper contacts than 300 are scaled down and those of 600 or more ignored.
bool limitDepth(float& depth) {
    if (!(0 < depth) || !(depth < 600)) return false;
    if (300 < depth) depth = float(0.2 * double(depth));
    return true;
}

// The bridge's roll at t from -1 to 1 along it, swinging over 160 frames with the far end
// lagging (0x80806C24 and 0x80805C24).
float bridgeRoll(float t, std::int32_t frame) {
    constexpr std::int16_t period = 160;
    const float lag = 0.7f * t, below = t - 1.f, above = 1.f + t;
    const float phase = (pi * float(2 * (frame % period))) / float(period);
    const float wave = sinIndex(toIndex * (phase + lag));
    return 0.12f * (above * (above * (below * (below * wave))));
}

// ObjTuribashi (0x80806C24). The deck runs along Z and sways about an axis 1000 above the
// object, with a raised plank every 1/37 of the half length and a 0.156 slope. Only road
// faces see it, as wood (variant 4), and the push is straight up.
AnalyticFloors::Contact bridge(Position3 d, float radius, std::uint32_t mask, std::int32_t counter) {
    constexpr float halfLength = 7243.31982421875f, pivotFactor = 2000, fullWidth = 2;
    static const float halfWidth = float(0x1.02ab851eb8522p+9 * double(0.8f));  // constructor
    if (std::abs(d[2]) > halfLength || std::abs(d[0]) > fullWidth * halfWidth) return {};

    const float roll = counter >= 240 ? bridgeRoll(-d[2] / halfLength, counted(counter)) : 0;
    if (!(mask & 1)) return {};

    const auto [sine, cosine] = sinCosIndex(toIndex * roll);
    const float along = d[2] / halfLength;
    const float plank = std::abs(30.f * cosIndex(toIndex * (.5f * (pi * (37.f * along))))) + 25.f;
    const float pivot = pivotFactor * -.5f;
    float depth = (radius + plank) + 0.156f * d[2];
    depth = -d[0] * sine + depth;
    depth = cosine * (-d[1] - pivot) + depth;
    depth = pivot + depth;
    if (!limitDepth(depth)) return {};
    return {1u << 0, depth, {sine, cosine, 0}, {0, depth, 0}, 0x0080};
}

constexpr float netLength = 13800;

// The net's height at s down its slope on a frame (0x80808308 and 0x80807FF4). The game's
// wave number along the net reads a static variable that nothing writes.
float netHeight(float s, std::int32_t frame) {
    constexpr float waveNumber = 0;
    const float u = (pi * (2.f * s)) / netLength;
    const float time = (pi * float(frame)) / 35.f;
    const float wave = sinIndex(toIndex * (u * waveNumber + time));
    const float sag = sinIndex(toIndex * (u * .5f));
    return (550.f * sag) * wave - 910.f * u;
}

// ObjAmi (0x80808CA8 with 0x80808308). The net runs from the object toward -Z, falling 910
// per radian of the length phase, while a standing wave of 550 cycles every 70 frames. Any
// floor query sees it as trickable type 29 with one fixed normal. The game's end boost zone
// and sticky push also read static variables that nothing writes, so they never apply.
AnalyticFloors::Contact net(Position3 d, float radius, std::uint32_t mask, std::int32_t counter) {
    constexpr float halfWidth = 2600;
    const float s = d[2] * -1.f;
    if (0 > s || s > netLength || std::abs(d[0]) > halfWidth) return {};
    if (!(mask & CoursePhysics::floorMask)) return {};

    float depth = radius - (d[1] - netHeight(s, counted(counter)));
    if (!limitDepth(depth)) return {};
    static const Position3 normal = [] {  // EGG::Vector3f::normalise2
        const Position3 v{0, 1.5f, -.5f};
        const float scale = math::inverseRoot((v[0] * v[0] + v[1] * v[1]) + v[2] * v[2]);
        return Position3{v[0] * scale, v[1] * scale, v[2] * scale};
    }();
    return {1u << 29, depth, normal, {normal[0] * depth, normal[1] * depth, normal[2] * depth}, 0x201d};
}

// ObjAurora's road runs 15000 along +Z from the object and 2000 to either side.
constexpr float waveLength = 15000, waveHalfWidth = 2000;

// The road's height at w along it on a frame (0x807FAF10 with 0x807FAFFC): a travelling wave
// whose amplitude grows along the road. Its phase speed along the road is lowest 30 seconds
// into the race counter and reaches its cap of four after about 134.
float waveHeight(float w, std::int32_t frame) {
    const float time = float(frame);
    const float p = (time / 60.f - 30.f) / 60.f;
    float speed = 1.f + p * p;
    if (!(speed < 4.f)) speed = 4.f;
    const float s = (pi * (2.f * w)) / waveLength;
    const float phase = s * speed + (pi * time) / 50.f;
    return (s * 80.f) * sinIndex(toIndex * phase);
}

// ObjAurora (0x807FBAC0 and 0x807FBE6C with 0x807FB060). Any floor query sees trickable road
// (type 23, variant 7) pushed straight up, and over its last 2400 also a boost ramp. Unlike
// the bridge and the net, a deep contact scales by the single precision 0.2. The game works
// out the wave's slope and then replaces it with a level normal. The optional sticky push
// reads a static that nothing writes, so it never applies.
AnalyticFloors::Contact wave(Position3 d, float radius, std::uint32_t mask, std::int32_t counter) {
    constexpr float rampStart = waveLength - 600.f * 4.f;
    if (0 > d[2] || d[2] > waveLength || std::abs(d[0]) > waveHalfWidth) return {};
    if (!(mask & CoursePhysics::floorMask)) return {};
    float depth = radius - (d[1] - waveHeight(d[2], counted(counter)));
    if (!(0 < depth) || !(depth < 600)) return {};
    if (300 < depth) depth *= .2f;
    const std::uint32_t types = 1u << 23 | (d[2] > rampStart ? 1u << 7 : 0);
    return {types, depth, {0, 1, 0}, {0, depth, 0}, 0x20f7};
}

// ObjQuicksand (0x8080DED0). Its cycle of 2600 race frames (0x808D5E48) is a sinking state for
// 1200, a wave for 800 and a calm state for 600. In the wave the amplitude is 200 times the sine
// of an angle in degrees that rises with the wave's frame up to 165, holds at 15 and falls back
// over its last 300 frames.
constexpr float quicksandRadius = 9500;
constexpr std::int32_t sinkFrames = 1200, waveFrames = 800, calmFrames = 600;

float quicksandAmplitude(std::int32_t frame) {
    constexpr float level = 15, degreeToIndex = 0.7111111283302307f;  // 256 / 360
    const std::int32_t phase = frame % (sinkFrames + waveFrames + calmFrames);
    if (phase < sinkFrames || phase >= sinkFrames + waveFrames) return 0;
    const std::int32_t k = phase - sinkFrames;
    float angle = level;
    if (float(k) <= 180.f - level) angle = float(k);
    else if (!(20.f * level <= float(waveFrames - k))) angle = float(waveFrames - k) * level / (20.f * level);
    return 200.f * sinIndex(degreeToIndex * angle);
}

// 0x8080FE44: the quicksand pulls along the horizontal direction from its center, scaled by -1
// while sinking, 10 - k / 120 in the wave (straight up for its first 10 updates) and -k / 120 down
// to -1 when calm, k counting the state's own updates. That is 13 x 2000 over the distance,
// clamped to [3000, 9500]. Each step rounds to single precision; the plain ratio 1 / distance is
// formed first (0x806A62A4).
Position3 quicksandMovement(Position3 d, std::int32_t counter) {
    const float r = math::root(d[2] * d[2] + d[0] * d[0]);
    const std::int32_t phase = counter % (sinkFrames + waveFrames + calmFrames);
    const std::int32_t k = phase < sinkFrames ? phase : phase < sinkFrames + waveFrames ? phase - sinkFrames
                                                                                          : phase - (sinkFrames + waveFrames);
    const float rate = -10.f / float(sinkFrames), elapsed = float(k);
    float pull = -1;
    if (phase >= sinkFrames + waveFrames) pull = std::clamp(rate * elapsed, -1.f, 0.f);
    else if (phase >= sinkFrames) pull = 10.f + rate * elapsed;
    Position3 direction{d[0], 0, d[2]};
    // EGG::Vector3f::normalise2 leaves a zero vector alone.
    if (const float length = d[0] * d[0] + d[2] * d[2]; length > 0) {
        const float scale = math::inverseRoot(length);
        direction = {d[0] * scale, 0, d[2] * scale};
    }
    if (phase >= sinkFrames && phase < sinkFrames + waveFrames && elapsed < 10) direction = {0, 1, 0};
    const float reach = 1.f / std::clamp(r, 3000.f, quicksandRadius);
    Position3 v{};
    for (unsigned i = 0; i < 3; ++i) v[i] = ((direction[i] * pull) * 13.f) * 2000.f * reach;
    return v;
}

// 0x8080F23C and 0x80811720 with the table sine: the surface lies q (A sin(1.5 q + pi t / 40)
// - 360) above the object, where q = 2 pi - 2 pi R / 9500 at horizontal distance R. Inside 3000
// it is type 2, elsewhere type 1, and within 360 of the center outside the wave a type 16
// variant 6 face once the timer runs. In the wave the face is trickable (setCurrentColTrickable,
// attribute bit 13). The push is straight up, and the contact offers its movement vector at its
// depth. Not ported: the mode of a first setting of 1 (0x809C4308), whose state and count another
// object sets (0x8080D9C0), and the alternate contact after a miss behind 0x809C4300, which no
// code writes.
AnalyticFloors::Contact quicksand(Position3 d, float radius, std::uint32_t mask, std::int32_t counter) {
    const float r = std::sqrt(d[0] * d[0] + d[2] * d[2]);
    if (r > quicksandRadius) return {};
    if (!(mask & 0x20e90fffu)) return {};
    const float q = 2.f * pi - (pi * (2.f * r)) / quicksandRadius;
    const float amplitude = quicksandAmplitude(counter);
    const float swell = sinIndex(toIndex * (q * 1.5f + (pi * float(counter)) / 40.f));
    const float height = (q * amplitude) * swell - 360.f * q;
    const float depth = radius - (d[1] - height);
    if (!(depth > 0)) return {};
    const std::int32_t phase = counter % (sinkFrames + waveFrames + calmFrames);
    const bool wave = phase >= sinkFrames && phase < sinkFrames + waveFrames;
    constexpr std::uint16_t trickable = 0x2000;
    std::uint16_t attribute = (r <= 3000 ? 2 : 1) | (wave ? trickable : 0);
    if (r < 360 && counter != 0 && !wave) attribute = 16 | 6 << 5;
    // Any query that meets the floor mask with type 16 sees the face, whatever its own type bits.
    return {1u << (attribute & 0x1f), depth, {0, 1, 0}, {0, depth, 0}, attribute, quicksandMovement(d, counter)};
}

}  // namespace

AnalyticFloors::Contact AnalyticFloors::contact(const Placement& object, Position3 center, float radius,
                                                std::uint32_t mask, std::int32_t frame) {
    using math::operator-;
    const auto d = center - object.position;
    return object.id == bridgeId ? bridge(d, radius, mask, frame)
           : object.id == netId  ? net(d, radius, mask, frame)
           : object.id == waveId ? wave(d, radius, mask, frame)
           : object.id == quicksandId ? quicksand(d, radius, mask, frame)
                                 : Contact{};
}

AnalyticFloors::Pose AnalyticFloors::pose(std::uint16_t id, const ObjectClock& clock) {
    // The objects read the race timer only from the race stage on.
    const bool racing = clock.racing();
    const std::int32_t counter = clock.raceTimer;
    Pose result;
    if (id == bridgeId) {
        // 0x80805C24: joint0(i + 1) turns about Z against the roll, for i from 1 to 36.
        const std::int32_t frame = counted(racing ? counter : 0);
        for (unsigned i = 1; i <= maximumJoints; ++i) {
            const float t = -1.f + (2.f * float(i + 1)) / 38.f;
            result.joints[i - 1] = {0, 0, (180.f * -bridgeRoll(t, frame)) / pi};
        }
    } else if (id == netId) {
        // 0x80807FF4: joint(k + 1) sits 600 k along the net at its height there.
        const std::int32_t frame = counted(racing ? counter : 0);
        for (unsigned k = 0; k < jointCount(netId); ++k) {
            const float s = 600.f * float(k);
            result.joints[k] = {s, netHeight(s, frame), 0};
        }
    } else if (id == waveId) {
        // 0x807FAC84: joint(k + 2) moves to 416.66 (k + 2) along the road with the height found
        // at 416.66 k, for k from 1 to 36. Until the race the object reads its own count of
        // earlier updates, which its constructor leaves as the allocation found it, taken as zero.
        const std::int32_t updates = std::int32_t(clock.updates) - 1;
        const std::int32_t frame = counted(racing ? counter : std::max(0, updates));
        for (unsigned k = 1; k <= maximumJoints; ++k)
            result.joints[k - 1] = {416.66f * float(k + 2), waveHeight(416.66f * float(k), frame), 0};
    }
    return result;
}

}  // namespace native::course
