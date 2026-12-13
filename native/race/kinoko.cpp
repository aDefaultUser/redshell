#include "kinoko.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

#include "physics_math.hpp"
#include "table_trig.hpp"

namespace native::course {
namespace {
constexpr std::uint16_t up = 501, bend = 502, still = 506;
constexpr float degree = std::numbers::pi_v<float> / 180;  // 0x3C8EFA35, as Obj_construct uses
constexpr float turn = 2 * std::numbers::pi_v<float>;      // 0x40C90FDB

constexpr float toIndex = 128 / std::numbers::pi_v<float>;  // EGG::Math sin and cos (0x8022F860)

float sine(float radians) { return math::sinCosIndex(radians * toIndex)[0]; }
float cosine(float radians) { return math::sinCosIndex(radians * toIndex)[1]; }

// Broadway fres for a normal single. Its 32 segments cover the top fraction bits and are
// interpolated over the next ten with a half step rounded down. The table values were
// measured on hardware and published by the Dolphin project in
// Source/Core/Common/FloatUtils.cpp, and only that numerical data is used here.
float reciprocalEstimate(float value) {
    static constexpr std::array<std::array<std::uint32_t, 2>, 32> segments{{
        {0x7FF800, 0x3E1}, {0x783800, 0x3A7}, {0x70EA00, 0x371}, {0x6A0800, 0x340}, {0x638800, 0x313},
        {0x5D6200, 0x2EA}, {0x579000, 0x2C4}, {0x520800, 0x2A0}, {0x4CC800, 0x27F}, {0x47CA00, 0x261},
        {0x430800, 0x245}, {0x3E8000, 0x22A}, {0x3A2C00, 0x212}, {0x360800, 0x1FB}, {0x321400, 0x1E5},
        {0x2E4A00, 0x1D1}, {0x2AA800, 0x1BE}, {0x272C00, 0x1AC}, {0x23D600, 0x19B}, {0x209E00, 0x18B},
        {0x1D8800, 0x17C}, {0x1A9000, 0x16E}, {0x17AE00, 0x15B}, {0x14F800, 0x15B}, {0x124400, 0x143},
        {0x0FBE00, 0x143}, {0x0D3800, 0x12D}, {0x0ADE00, 0x12D}, {0x088400, 0x11A}, {0x065000, 0x11A},
        {0x041C00, 0x108}, {0x020C00, 0x106},
    }};
    const auto bits = std::bit_cast<std::uint32_t>(value);
    const std::uint32_t exponent = (bits >> 23) & 0xff, fraction = bits & 0x7fffff;
    if (exponent == 0 || exponent >= 253) return 1 / value;  // outside the ranges a pose produces
    const auto& [base, step] = segments[fraction >> 18];
    const std::uint32_t estimate = base - (step * ((fraction >> 8) & 0x3ff) + 1) / 2;
    return std::bit_cast<float>((bits & 0x80000000u) | ((253 - exponent) << 23) | estimate);
}
}  // namespace

// EGG::Matrix34f::makeRT (0x8022FE14) with the table sine and cosine, no fused products.
std::array<float, 12> ObjectFrame::makeRT(const Position3& radians, const Position3& position) {
    const auto [sx, cx] = math::sinCosIndex(radians[0] * toIndex);
    const auto [sy, cy] = math::sinCosIndex(radians[1] * toIndex);
    const auto [sz, cz] = math::sinCosIndex(radians[2] * toIndex);
    const float cxcz = cx * cz, sxsy = sx * sy, cxsz = cx * sz;
    return {cy * cz, sxsy * cz - cxsz, cxcz * sy + sx * sz, position[0],
            cy * sz, cxcz + sxsy * sz, cxsz * sy - sx * cz, position[1],
            -sy,     sx * cy,          cx * cy,             position[2]};
}

// EGG::Math atan2 is the table angle times pi / 128 and asin the library's double asin, both
// rounded to singles. Within about 0.08 degrees of a pitch of 90 the roll is taken as zero.
Position3 ObjectFrame::calcRPY(const std::array<float, 12>& m) {
    const auto atan2 = [](float y, float x) { return (std::numbers::pi_v<float> / 128) * trig::atan2Index(y, x); };
    const float m20 = m[8], size = m20 > 0 ? m20 : -m20;
    if (size > 0.999998987f)
        return {0, m20 / size * -(std::numbers::pi_v<float> / 2), atan2(-m[1], -m20 * m[2])};
    return {atan2(m[9], m[10]), float(std::asin(double(-m20))), atan2(m[4], m[0])};
}

// PSMTXInverse (0x80199FC8): cofactors as single fused differences, the determinant's reciprocal
// from fres refined by one Newton step, then the translation.
std::array<float, 12> ObjectFrame::invert(const std::array<float, 12>& m) {
    const auto cross = [](float a, float b, float c, float d) { return std::fma(a, b, -(c * d)); };
    const float c00 = cross(m[5], m[10], m[9], m[6]), c01 = cross(m[9], m[2], m[1], m[10]),
                c02 = cross(m[1], m[6], m[5], m[2]), c10 = cross(m[6], m[8], m[10], m[4]),
                c11 = cross(m[10], m[0], m[2], m[8]), c12 = cross(m[2], m[4], m[6], m[0]),
                c20 = cross(m[4], m[9], m[5], m[8]), c21 = cross(m[1], m[8], m[0], m[9]),
                c22 = cross(m[0], m[5], m[1], m[4]);
    const float determinant = std::fma(m[8], c02, std::fma(m[4], c01, m[0] * c00));
    if (determinant == 0) return m;
    const float estimate = reciprocalEstimate(determinant);
    const float scale = std::fma(-determinant, estimate * estimate, estimate + estimate);
    std::array<float, 12> out{c00 * scale, c01 * scale, c02 * scale, 0, c10 * scale, c11 * scale,
                              c12 * scale, 0, c20 * scale, c21 * scale, c22 * scale, 0};
    for (int r = 0; r < 3; ++r) {
        float* row = &out[r * 4];
        row[3] = -std::fma(row[2], m[11], std::fma(row[1], m[7], row[0] * m[3]));
    }
    return out;
}

ObjectFrame ObjectFrame::make(const Position3& radians, const Position3& position) {
    ObjectFrame frame;
    frame.matrix = makeRT(radians, position);
    frame.inverse = invert(frame.matrix);
    return frame;
}

// PSMTXMultVec (0x8019A91C): x' = fma(m02, z, m00 x) + (m03 + m01 y).
Position3 ObjectFrame::toLocal(const Position3& v) const {
    Position3 out;
    for (int r = 0; r < 3; ++r) {
        const float* m = &inverse[r * 4];
        out[r] = std::fma(m[2], v[2], m[0] * v[0]) + (m[3] + m[1] * v[1]);
    }
    return out;
}

// PSMTXMultVecSR (0x8019A970): x' = fma(m02, z, m00 x + m01 y).
Position3 ObjectFrame::rotate(const Position3& v) const {
    Position3 out;
    for (int r = 0; r < 3; ++r) {
        const float* m = &matrix[r * 4];
        out[r] = std::fma(m[2], v[2], m[0] * v[0] + m[1] * v[1]);
    }
    return out;
}

Position3 ObjectFrame::multVector33(const std::array<float, 12>& m, const Position3& v) {
    Position3 out;
    for (int r = 0; r < 3; ++r) {
        const float* row = &m[r * 4];
        out[r] = (row[0] * v[0] + row[1] * v[1]) + row[2] * v[2];
    }
    return out;
}

bool isKinoko(std::uint16_t objectId) { return objectId == up || objectId == bend || objectId == still; }

// The resource name (vtable +0x38): kinoko_r or kinoko_d_r for the moving kinds (0x80807D8C), kinoko_g
// or kinoko_d_g for kinoko_nm (0x80827A74). kinoko_ud tests a field its constructor never writes
// (+0x154, 0x80807DFC), taken here as zero.
std::string kinokoCollisionFile(std::uint16_t objectId, std::int16_t firstSetting) {
    switch (objectId) {
        case up: return "kinoko_r.kcl";
        case bend: return firstSetting ? "kinoko_d_r.kcl" : "kinoko_r.kcl";
        case still: return firstSetting ? "kinoko_d_g.kcl" : "kinoko_g.kcl";
        default: return {};
    }
}

// ObjKinokoUd_construct (0x80807950) and ObjKinokoBend_construct (0x80807B7C): settings 1 to 4 are
// the rise in units (kinoko_ud) or sway in degrees (kinoko_bend), the period (at least 2), the
// starting counter and the hold at the top.
KinokoMotion::KinokoMotion(const KinokoCollision& object)
    : id(object.objectId), position_(object.position), base(object.position) {
    for (int i = 0; i < 3; ++i) baseRadians[i] = object.rotationDegrees[i] * degree;
    radians_ = baseRadians;
    collisionScale_ = object.scale[1];
    rise = object.settings[1];
    period = std::max<std::int16_t>(object.settings[2], 2);
    counter = object.settings[3];
    holdLength = object.settings[4];
    rate = turn / float(period);
    sway = float(object.settings[1]) * degree;
}

void KinokoMotion::update() {
    if (id == up) {
        // 0x80807A54: rise·(1 + cos(rate·counter))·0.5 above the placement, holding at the half
        // period for holdLength + 1 updates.
        position_[1] = base[1] + (float(rise) * (1 + cosine(rate * float(counter)))) * .5f;
        if (hold == 0) ++counter;
        if (counter == period / 2) ++hold;
        if (hold > holdLength) hold = 0;
        if (counter > period) counter = 0;
    } else if (id == bend) {
        // 0x80807C98: the placement rotation plus a Z sway, turned by the current pose's matrix.
        const Position3 target{baseRadians[0], baseRadians[1], baseRadians[2] + sway * sine(rate * float(counter))};
        const auto m = ObjectFrame::makeRT(radians_, position_);
        for (int r = 0; r < 3; ++r)
            radians_[r] = m[r * 4 + 2] * target[2] + (m[r * 4] * target[0] + m[r * 4 + 1] * target[1]);
        const std::int16_t last = counter++;
        if (last >= period) counter = 0;
    }
}

}  // namespace native::course
