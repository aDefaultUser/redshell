#include "gx/interpolator.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "gx/xf.h"

namespace redshell::gx {
namespace {

// A draw whose eye-space position moves by more than this fraction of its distance
// (or size) between the frames has jumped: it is drawn as recorded.
constexpr double kMaxJump = 0.5;
// Rotations faster than this per frame (radians) are not slerped (spinning wheels would
// alias); the translation still is.
constexpr double kMaxRotation = 0.6;
// A projection whose field of view or depth terms change by more than this fraction
// between the frames, or whose off-center shift moves by more than this much of clip
// space (2 spans the screen), is a cut.
constexpr double kMaxProjectionChange = 0.2;
// At least this many paired draws, more than half of them jumping: a camera cut.
constexpr uint32_t kCutMinimumDraws = 4;

using Mat4d = std::array<double, 16>;  // row-major

Mat4d multiply(const Mat4d& a, const Mat4d& b) {
    Mat4d out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double sum = 0;
            for (int k = 0; k < 4; ++k) sum += a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = sum;
        }
    }
    return out;
}

// Gauss-Jordan elimination with partial pivoting; false when (nearly) singular.
bool invert(Mat4d m, Mat4d& out) {
    out = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    double largest = 0;
    for (double v : m) largest = std::max(largest, std::fabs(v));
    if (!(largest > 0) || !std::isfinite(largest)) return false;
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r) {
            if (std::fabs(m[r * 4 + col]) > std::fabs(m[pivot * 4 + col])) pivot = r;
        }
        if (std::fabs(m[pivot * 4 + col]) < largest * 1e-12) return false;
        for (int c = 0; c < 4; ++c) {
            std::swap(m[col * 4 + c], m[pivot * 4 + c]);
            std::swap(out[col * 4 + c], out[pivot * 4 + c]);
        }
        const double scale = 1.0 / m[col * 4 + col];
        for (int c = 0; c < 4; ++c) {
            m[col * 4 + c] *= scale;
            out[col * 4 + c] *= scale;
        }
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double factor = m[r * 4 + col];
            for (int c = 0; c < 4; ++c) {
                m[r * 4 + c] -= factor * m[col * 4 + c];
                out[r * 4 + c] -= factor * out[col * 4 + c];
            }
        }
    }
    return true;
}

// Model-view matrix, perspective projection and the viewport folded into the EFB's
// clip space, exactly as transform_vertices() applies them.
Mat4d clip_transform(const float m[12], const float p[6], const float v[6]) {
    const Mat4d model{m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], 0, 0, 0, 1};
    const Mat4d projection{p[0], 0, p[1], 0, 0, p[2], p[3], 0, 0, 0, p[4], p[5], 0, 0, -1, 0};
    const double w = kEfbWidth, h = kEfbHeight, z = 16777216.0;
    const Mat4d viewport{v[0] * 2 / w, 0, 0, (v[3] - 342.0) * 2 / w - 1,
                         0, v[1] * 2 / h, 0, (v[4] - 342.0) * 2 / h - 1,
                         0, 0, v[2] / z, v[5] / z,
                         0, 0, 0, 1};
    return multiply(viewport, multiply(projection, model));
}

// The clip transform with its z row replaced by the constant 1: the map from object space
// to (x, y, 1, w), which corrections invert. Recovering the constant from clip z instead,
// as (z - a w) / b, cancels catastrophically in single precision for distant geometry
// when the camera moves along its view: the far plane would clip skies and backdrops on
// some interpolated frames and not others.
Mat4d constant_depth(Mat4d clip) {
    clip[8] = clip[9] = clip[10] = 0;
    clip[11] = 1;
    return clip;
}

struct Pose {
    double rotation[4];  // quaternion x, y, z, w
    double scale[3];
    double translation[3];
};

// Splits a 3x4 matrix into rotation, per-axis scale and translation; false when the
// upper 3x3 is singular or sheared (it would not survive the round trip).
bool decompose(const float m[12], Pose& pose) {
    double r[3][3];
    for (int c = 0; c < 3; ++c) {
        const double x = m[c], y = m[4 + c], z = m[8 + c];
        const double length = std::sqrt(x * x + y * y + z * z);
        if (!(length > 1e-12) || !std::isfinite(length)) return false;
        pose.scale[c] = length;
        r[0][c] = x / length, r[1][c] = y / length, r[2][c] = z / length;
    }
    const double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) -
                       r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                       r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (det < 0) {  // a mirror: keep a proper rotation and fold the reflection into the x scale
        pose.scale[0] = -pose.scale[0];
        for (auto& row : r) row[0] = -row[0];
    }
    for (int a = 0; a < 3; ++a) {
        for (int b = a; b < 3; ++b) {
            const double d = r[0][a] * r[0][b] + r[1][a] * r[1][b] + r[2][a] * r[2][b];
            if (std::fabs(d - (a == b ? 1.0 : 0.0)) > 1e-3) return false;
        }
    }
    double* q = pose.rotation;
    const double trace = r[0][0] + r[1][1] + r[2][2];
    if (trace > 0) {
        const double s = std::sqrt(trace + 1.0) * 2;
        q[3] = 0.25 * s, q[0] = (r[2][1] - r[1][2]) / s, q[1] = (r[0][2] - r[2][0]) / s, q[2] = (r[1][0] - r[0][1]) / s;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const double s = std::sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]) * 2;
        q[3] = (r[2][1] - r[1][2]) / s, q[0] = 0.25 * s, q[1] = (r[0][1] + r[1][0]) / s, q[2] = (r[0][2] + r[2][0]) / s;
    } else if (r[1][1] > r[2][2]) {
        const double s = std::sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]) * 2;
        q[3] = (r[0][2] - r[2][0]) / s, q[0] = (r[0][1] + r[1][0]) / s, q[1] = 0.25 * s, q[2] = (r[1][2] + r[2][1]) / s;
    } else {
        const double s = std::sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]) * 2;
        q[3] = (r[1][0] - r[0][1]) / s, q[0] = (r[0][2] + r[2][0]) / s, q[1] = (r[1][2] + r[2][1]) / s, q[2] = 0.25 * s;
    }
    for (int i = 0; i < 3; ++i) pose.translation[i] = m[4 * i + 3];
    return true;
}

void compose(const Pose& pose, float m[12]) {
    const double x = pose.rotation[0], y = pose.rotation[1], z = pose.rotation[2], w = pose.rotation[3];
    const double r[3][3] = {
        {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
        {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
        {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)},
    };
    for (int row = 0; row < 3; ++row) {
        for (int c = 0; c < 3; ++c) m[4 * row + c] = static_cast<float>(r[row][c] * pose.scale[c]);
        m[4 * row + 3] = static_cast<float>(pose.translation[row]);
    }
}

double quaternion_dot(const Pose& a, const Pose& b) {
    double d = 0;
    for (int i = 0; i < 4; ++i) d += a.rotation[i] * b.rotation[i];
    return d;
}

// The rotation angle between two poses, in radians.
double rotation_angle(const Pose& a, const Pose& b) {
    return 2.0 * std::acos(std::min(1.0, std::fabs(quaternion_dot(a, b))));
}

void slerp(const Pose& a, const Pose& b, double t, double out[4]) {
    double d = quaternion_dot(a, b);
    const double sign = d < 0 ? -1.0 : 1.0;  // the shorter way round
    d = std::fabs(d);
    double wa = 1 - t, wb = t;
    if (d < 0.9995) {
        const double theta = std::acos(d), s = std::sin(theta);
        wa = std::sin((1 - t) * theta) / s;
        wb = std::sin(t * theta) / s;
    }
    double length = 0;
    for (int i = 0; i < 4; ++i) {
        out[i] = wa * a.rotation[i] + wb * sign * b.rotation[i];
        length += out[i] * out[i];
    }
    length = std::sqrt(length);
    for (int i = 0; i < 4; ++i) out[i] /= length;
}

float lerp(float a, float b, float t) { return a + (b - a) * t; }

double length3(const double v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

// Where one slot's motion comes from: the older frame's matrix and projection.
struct Source {
    const float* matrix;
    const float* projection;
};

// Whether `curr`'s slot moved too far from `from` between the frames (a cut or teleport).
bool jumped(const float from[12], const float to[12], const float bounds[6]) {
    const double center[3] = {(bounds[0] + bounds[3]) * 0.5, (bounds[1] + bounds[4]) * 0.5,
                              (bounds[2] + bounds[5]) * 0.5};
    const double extent[3] = {double{bounds[3]} - bounds[0], double{bounds[4]} - bounds[1],
                              double{bounds[5]} - bounds[2]};
    double a[3], b[3], delta[3];
    double scale = 0;
    for (int r = 0; r < 3; ++r) {
        a[r] = from[4 * r] * center[0] + from[4 * r + 1] * center[1] + from[4 * r + 2] * center[2] + from[4 * r + 3];
        b[r] = to[4 * r] * center[0] + to[4 * r + 1] * center[1] + to[4 * r + 2] * center[2] + to[4 * r + 3];
        delta[r] = b[r] - a[r];
        const double column[3] = {to[r], to[4 + r], to[8 + r]};
        scale = std::max(scale, length3(column));
    }
    const double reference = std::max({length3(a), length3(b), length3(extent) * scale});
    const double distance = length3(delta);
    return !std::isfinite(distance) || distance > kMaxJump * reference;
}

bool projection_changed(const float a[6], const float b[6]) {
    if (a[0] == 0 || a[2] == 0) return true;  // no field of view to keep
    for (int i : {0, 2, 4, 5}) {  // the x and y scales and the depth terms
        const double reference = std::max(std::fabs(a[i]), std::fabs(b[i]));
        if (!(std::fabs(a[i] - b[i]) <= kMaxProjectionChange * reference)) return true;
    }
    for (int i : {1, 3}) {  // the off-center shifts
        if (!(std::fabs(a[i] - b[i]) <= kMaxProjectionChange)) return true;
    }
    return false;
}

// interpolate_matrix(); with `limit_rotation` a rotation faster than kMaxRotation is not
// slerped (spinning wheels would alias): it takes the newer orientation as is.
void blend(const float from[12], const float to[12], float alpha, bool limit_rotation, float out[12]) {
    if (alpha <= 0.0f || alpha >= 1.0f) {
        std::memcpy(out, alpha <= 0.0f ? from : to, 12 * sizeof(float));
        return;
    }
    Pose a, b;
    if (!decompose(from, a) || !decompose(to, b)) {
        for (int i = 0; i < 12; ++i) out[i] = lerp(from[i], to[i], alpha);
        return;
    }
    if ((a.scale[0] < 0) != (b.scale[0] < 0)) {
        // Mirrored in one frame only: blending would flatten it on the way. A cut.
        std::memcpy(out, to, 12 * sizeof(float));
        return;
    }
    Pose mixed = b;
    if (!limit_rotation || rotation_angle(a, b) <= kMaxRotation) slerp(a, b, alpha, mixed.rotation);
    for (int i = 0; i < 3; ++i) {
        mixed.scale[i] = a.scale[i] + (b.scale[i] - a.scale[i]) * alpha;
        mixed.translation[i] = a.translation[i] + (b.translation[i] - a.translation[i]) * alpha;
    }
    compose(mixed, out);
}

// The correction taking `curr`'s vertices of one slot to their pose at `alpha`.
bool correction(const Source& source, const DrawMotion& curr, uint32_t slot, float alpha, Mat4& out) {
    float matrix[12], projection[6];
    blend(source.matrix, curr.matrices[slot], alpha, true, matrix);
    for (int i = 0; i < 6; ++i) projection[i] = lerp(source.projection[i], curr.projection[i], alpha);
    Mat4d inverse;
    if (!invert(constant_depth(clip_transform(curr.matrices[slot], curr.projection, curr.viewport)), inverse)) {
        return false;
    }
    const Mat4d k = multiply(clip_transform(matrix, projection, curr.viewport), inverse);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const double v = k[r * 4 + c];
            if (!std::isfinite(v)) return false;
            out[c * 4 + r] = static_cast<float>(v);
        }
    }
    return true;
}

uint64_t hash_floats(const float* values, size_t count, uint64_t hash) {
    for (size_t i = 0; i < count; ++i) {
        uint32_t word;
        std::memcpy(&word, &values[i], sizeof word);
        hash = (hash ^ word) * 0x9E3779B97F4A7C15ull;
        hash ^= hash >> 29;
    }
    return hash;
}

// Same object bounds within a quarter of their size (vertex data may animate a little).
bool same_bounds(const float a[6], const float b[6]) {
    double size = 0;
    for (int i = 0; i < 3; ++i) {
        size = std::max({size, std::fabs(double{a[i + 3]} - a[i]), std::fabs(double{b[i + 3]} - b[i])});
    }
    const double tolerance = 0.25 * size + 1e-4;
    for (int i = 0; i < 6; ++i) {
        if (!(std::fabs(double{a[i]} - b[i]) <= tolerance)) return false;
    }
    return true;
}

}  // namespace

void interpolate_matrix(const float from[12], const float to[12], float alpha, float out[12]) {
    blend(from, to, alpha, false, out);
}

std::vector<int32_t> match_draws(std::span<const DrawMotion> prev, std::span<const DrawMotion> curr) {
    auto movable = [](const DrawMotion& d) { return d.perspective && d.slots != 0 && d.slots <= kMotionSlots; };
    std::unordered_map<uint64_t, std::vector<int32_t>> by_key;
    for (size_t i = 0; i < prev.size(); ++i) {
        if (movable(prev[i])) by_key[prev[i].key].push_back(static_cast<int32_t>(i));
    }
    std::unordered_map<uint64_t, size_t> occurrences;
    std::vector<int32_t> matches(curr.size(), -1);
    for (size_t i = 0; i < curr.size(); ++i) {
        const DrawMotion& draw = curr[i];
        if (!movable(draw)) continue;
        const size_t occurrence = occurrences[draw.key]++;
        const auto it = by_key.find(draw.key);
        if (it == by_key.end() || occurrence >= it->second.size()) continue;
        const DrawMotion& candidate = prev[it->second[occurrence]];
        if (candidate.slots == draw.slots && same_bounds(candidate.bounds, draw.bounds)) {
            matches[i] = it->second[occurrence];
        }
    }
    return matches;
}

void plan_motion(std::span<const DrawMotion> prev, std::span<const DrawMotion> curr,
                 std::span<const int32_t> matches, float alpha, MotionPlan& plan) {
    plan.first.assign(curr.size(), -1);
    plan.corrections.clear();
    plan.interpolated = 0;
    plan.cut = false;
    if (matches.size() != curr.size() || alpha >= 1.0f) return;
    alpha = std::max(alpha, 0.0f);

    // Pairs that moved plausibly, and the older matrix of every newer matrix among them.
    struct Pairing {
        const float* curr_matrix;
        const float* curr_projection;
        Source source;
    };
    std::unordered_map<uint64_t, Pairing> sources;
    std::vector<uint8_t> usable(curr.size(), 0);
    uint32_t paired = 0, jumps = 0;
    for (size_t i = 0; i < curr.size(); ++i) {
        if (matches[i] < 0 || static_cast<size_t>(matches[i]) >= prev.size()) continue;
        const DrawMotion& a = prev[matches[i]];
        const DrawMotion& b = curr[i];
        if (b.slots == 0 || b.slots > kMotionSlots || a.slots < b.slots) continue;
        ++paired;
        bool ok = !projection_changed(a.projection, b.projection);
        for (uint32_t s = 0; ok && s < b.slots; ++s) ok = !jumped(a.matrices[s], b.matrices[s], b.bounds);
        if (!ok) {
            ++jumps;
            continue;
        }
        usable[i] = 1;
        for (uint32_t s = 0; s < b.slots; ++s) {
            const uint64_t key = hash_floats(b.projection, 6, hash_floats(b.matrices[s], 12, 0xCBF29CE484222325ull));
            sources.try_emplace(key, Pairing{b.matrices[s], b.projection, {a.matrices[s], a.projection}});
        }
    }
    if (paired >= kCutMinimumDraws && jumps * 2 > paired) {
        plan.cut = true;
        return;
    }

    // Draws with the same motion share one block of corrections (and can be drawn together).
    std::unordered_map<uint64_t, int32_t> blocks;
    Source slot_sources[kMotionSlots];
    for (size_t i = 0; i < curr.size(); ++i) {
        const DrawMotion& b = curr[i];
        if (!b.perspective || b.slots == 0 || b.slots > kMotionSlots) continue;
        bool ok = true;
        if (usable[i]) {
            const DrawMotion& a = prev[matches[i]];
            for (uint32_t s = 0; s < b.slots; ++s) slot_sources[s] = {a.matrices[s], a.projection};
        } else if (matches[i] < 0) {
            // Unpaired: borrow the motion of a paired draw with the same matrix and projection.
            for (uint32_t s = 0; ok && s < b.slots; ++s) {
                const uint64_t key =
                    hash_floats(b.projection, 6, hash_floats(b.matrices[s], 12, 0xCBF29CE484222325ull));
                const auto it = sources.find(key);
                ok = it != sources.end() &&
                     std::memcmp(it->second.curr_matrix, b.matrices[s], 12 * sizeof(float)) == 0 &&
                     std::memcmp(it->second.curr_projection, b.projection, 6 * sizeof(float)) == 0;
                if (ok) slot_sources[s] = it->second.source;
            }
        } else {
            ok = false;  // paired, but it jumped
        }
        if (!ok) continue;
        uint64_t key = hash_floats(b.viewport, 6, hash_floats(b.projection, 6, b.slots));
        for (uint32_t s = 0; s < b.slots; ++s) {
            key = hash_floats(b.matrices[s], 12, key);
            key = hash_floats(slot_sources[s].matrix, 12, hash_floats(slot_sources[s].projection, 6, key));
        }
        if (const auto it = blocks.find(key); it != blocks.end()) {
            plan.first[i] = it->second;
            ++plan.interpolated;
            continue;
        }
        const size_t first = plan.corrections.size();
        plan.corrections.resize(first + kMotionSlots);
        for (uint32_t s = 0; ok && s < b.slots; ++s) ok = correction(slot_sources[s], b, s, alpha, plan.corrections[first + s]);
        if (!ok) {
            plan.corrections.resize(first);
            continue;
        }
        for (uint32_t s = b.slots; s < kMotionSlots; ++s) plan.corrections[first + s] = plan.corrections[first];
        plan.first[i] = static_cast<int32_t>(first);
        blocks.emplace(key, plan.first[i]);
        ++plan.interpolated;
    }
}

}  // namespace redshell::gx
