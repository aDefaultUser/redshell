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
    for (double v : m) {
        if (!std::isfinite(v)) return false;  // std::max would drop a NaN
        largest = std::max(largest, std::fabs(v));
    }
    if (!(largest > 0)) return false;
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

// How a slot blends from `from` to `to`; with `limit_rotation` a rotation faster than
// kMaxRotation is not slerped (spinning wheels would alias): it keeps the newer one.
SlotMotion::Blend classify(const float from[12], const float to[12], bool limit_rotation, Pose& a, Pose& b) {
    if (!decompose(from, a) || !decompose(to, b)) return SlotMotion::Blend::Elements;
    // Mirrored in one frame only: blending would flatten it on the way. A cut.
    if ((a.scale[0] < 0) != (b.scale[0] < 0)) return SlotMotion::Blend::Newest;
    if (limit_rotation && rotation_angle(a, b) > kMaxRotation) return SlotMotion::Blend::Slide;
    return SlotMotion::Blend::Pose;
}

void blend(const SlotMotion& m, float alpha, float out[12]) {
    if (alpha <= 0.0f || alpha >= 1.0f || m.blend == SlotMotion::Blend::Newest) {
        std::memcpy(out, alpha <= 0.0f ? m.from : m.to, 12 * sizeof(float));
        return;
    }
    if (m.blend == SlotMotion::Blend::Elements) {
        for (int i = 0; i < 12; ++i) out[i] = lerp(m.from[i], m.to[i], alpha);
        return;
    }
    const Pose& a = m.from_pose;
    const Pose& b = m.to_pose;
    Pose mixed = b;
    if (m.blend == SlotMotion::Blend::Pose) slerp(a, b, alpha, mixed.rotation);
    for (int i = 0; i < 3; ++i) {
        mixed.scale[i] = a.scale[i] + (b.scale[i] - a.scale[i]) * alpha;
        mixed.translation[i] = a.translation[i] + (b.translation[i] - a.translation[i]) * alpha;
    }
    compose(mixed, out);
}

// The correction taking the newer vertices of slot `m` to their pose at `alpha`; false
// when it is not finite.
bool correction(const SlotMotion& m, float alpha, Mat4& out) {
    float matrix[12], projection[6];
    blend(m, alpha, matrix);
    for (int i = 0; i < 6; ++i) projection[i] = lerp(m.from_projection[i], m.to_projection[i], alpha);
    Mat4d inverse;
    std::copy(m.inverse, m.inverse + 16, inverse.begin());
    const Mat4d k = multiply(clip_transform(matrix, projection, m.viewport), inverse);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const double v = k[r * 4 + c];
            if (!std::isfinite(v)) return false;
            out[c * 4 + r] = static_cast<float>(v);
        }
    }
    return true;
}

// Prepares slot `slot` of `curr` to move from `source`; false when its clip transform
// cannot be inverted.
bool prepare_slot(const Source& source, const DrawMotion& curr, uint32_t slot, SlotMotion& m) {
    Mat4d inverse;
    if (!invert(constant_depth(clip_transform(curr.matrices[slot], curr.projection, curr.viewport)), inverse)) {
        return false;
    }
    std::copy(inverse.begin(), inverse.end(), m.inverse);
    std::memcpy(m.from, source.matrix, sizeof m.from);
    std::memcpy(m.to, curr.matrices[slot], sizeof m.to);
    std::memcpy(m.from_projection, source.projection, sizeof m.from_projection);
    std::memcpy(m.to_projection, curr.projection, sizeof m.to_projection);
    std::memcpy(m.viewport, curr.viewport, sizeof m.viewport);
    m.blend = classify(m.from, m.to, true, m.from_pose, m.to_pose);
    return correction(m, 1.0f, m.newest);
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

// Repeated draws of one key compared pairwise for matching at most (larger groups pair up
// in order of occurrence).
constexpr size_t kMaxSpatialGroup = 64;

using Vec3 = std::array<double, 3>;

Mat4d affine(const float m[12]) {
    return {m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], 0, 0, 0, 1};
}

Vec3 transform_point(const Mat4d& m, const Vec3& p) {
    Vec3 out;
    for (int r = 0; r < 3; ++r) out[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
    return out;
}

double distance(const Vec3& a, const Vec3& b) {
    const double d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return length3(d);
}

// The eye-space center of a draw's bounds (under its first matrix).
Vec3 center(const DrawMotion& d) {
    const Vec3 local{(double{d.bounds[0]} + d.bounds[3]) * 0.5, (double{d.bounds[1]} + d.bounds[4]) * 0.5,
                     (double{d.bounds[2]} + d.bounds[5]) * 0.5};
    return transform_point(affine(d.matrices[0]), local);
}

// For each point, the distance to the nearest other point that is not at the same place
// (two passes over one object), or infinity.
void nearest_gaps(const std::vector<Vec3>& points, std::vector<double>& gaps) {
    gaps.assign(points.size(), INFINITY);
    for (size_t a = 0; a < points.size(); ++a) {
        const double reference = std::max(length3(points[a].data()), 1.0);
        for (size_t b = 0; b < points.size(); ++b) {
            const double d = distance(points[a], points[b]);
            if (b != a && d > 1e-4 * reference) gaps[a] = std::min(gaps[a], d);
        }
    }
}

// A draw that moved less than this fraction of the gap to its nearest neighbor stood still.
constexpr double kStationary = 0.05;

// Pairs the closest points first. A pair farther apart than half the gap to either one's
// nearest neighbor is ambiguous (a draw that left the view and another that entered it):
// it stays unpaired. `pairing[k]` is the index in `from` of `to[k]`'s pair, or -1.
void pair_nearest(const std::vector<Vec3>& from, const std::vector<Vec3>& to, const std::vector<double>& from_gaps,
                  const std::vector<double>& to_gaps, std::vector<int32_t>& pairing) {
    struct Candidate {
        double distance;
        uint32_t from, to;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(from.size() * to.size());
    for (uint32_t a = 0; a < from.size(); ++a) {
        for (uint32_t b = 0; b < to.size(); ++b) {
            const double d = distance(from[a], to[b]);
            if (std::isfinite(d) && d <= 0.5 * std::min(from_gaps[a], to_gaps[b])) candidates.push_back({d, a, b});
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& x, const Candidate& y) {
        return x.distance != y.distance ? x.distance < y.distance : x.to != y.to ? x.to < y.to : x.from < y.from;
    });
    std::vector<uint8_t> taken(from.size(), 0);
    for (const Candidate& c : candidates) {
        if (pairing[c.to] >= 0 || taken[c.from]) continue;
        pairing[c.to] = static_cast<int32_t>(c.from);
        taken[c.from] = 1;
    }
}

// Whether a nearest pairing found some draws standing still where another draw of the
// group was (a row of identical objects whose draw order shifted as one left the view
// and another entered it): pairing that row in order would move each into its neighbor.
bool shifted_in_place(const std::vector<Vec3>& from, const std::vector<Vec3>& to, const std::vector<double>& to_gaps,
                      const std::vector<int32_t>& pairing) {
    for (size_t k = 0; k < to.size(); ++k) {
        const int32_t j = pairing[k];
        if (j >= 0 && static_cast<size_t>(j) != k && distance(from[j], to[k]) <= kStationary * to_gaps[k]) {
            return true;
        }
    }
    return false;
}

// A paired draw of a key: where it stands in the newer frame's eye space and how far it
// moved there, the camera's motion taken out.
struct PairedMotion {
    uint64_t key;
    Vec3 position, displacement;
};

// Pairs runs of consecutive draws by order of occurrence where that moves the draws of a
// run alike (the wheels of one kart): each run's displacements stay within half the gap
// to a neighbor of its first one's. Several karts sharing a key move at their own speeds,
// fast enough that a wheel can end up nearer another's old place than its own. A run
// needs a draw of another key in `paired` moving alike beside it (the kart's body):
// otherwise it may be a row of objects leaving the view and another entering it. Draws
// outside such runs keep their nearest pairs, unless a run took their counterpart.
// `from` and `to` have the same size.
void pair_moving_runs(const std::vector<Vec3>& from, const std::vector<Vec3>& to, const std::vector<double>& to_gaps,
                      uint64_t key, const std::vector<PairedMotion>& paired, std::vector<int32_t>& pairing) {
    auto displacement = [&](size_t k) { return Vec3{to[k][0] - from[k][0], to[k][1] - from[k][1], to[k][2] - from[k][2]}; };
    auto supported = [&](size_t start, size_t end, const Vec3& motion, double gap) {
        Vec3 run_center{};
        for (size_t k = start; k < end; ++k) {
            for (int i = 0; i < 3; ++i) run_center[i] += to[k][i] / static_cast<double>(end - start);
        }
        double run_radius = 0;
        for (size_t k = start; k < end; ++k) run_radius = std::max(run_radius, distance(to[k], run_center));
        const double reach = std::max(2.0 * run_radius, 2.0 * gap);
        return std::any_of(paired.begin(), paired.end(), [&](const PairedMotion& p) {
            return p.key != key && distance(p.displacement, motion) < 0.5 * gap &&
                   length3(p.displacement.data()) > kStationary * gap && distance(p.position, run_center) <= reach;
        });
    };
    std::vector<uint8_t> in_run(to.size(), 0);
    for (size_t start = 0; start < to.size();) {
        const Vec3 first = displacement(start);
        size_t end = start + 1;
        while (end < to.size() && distance(displacement(end), first) < 0.5 * to_gaps[end]) ++end;
        double gap = INFINITY;
        bool finite_gaps = true;
        for (size_t k = start; k < end; ++k) {
            gap = std::min(gap, to_gaps[k]);
            finite_gaps = finite_gaps && std::isfinite(to_gaps[k]);
        }
        const double moved = length3(first.data());
        if (end - start >= 2 && finite_gaps && std::isfinite(moved) && moved > kStationary * gap &&
            supported(start, end, first, gap)) {
            std::fill(in_run.begin() + start, in_run.begin() + end, 1);
        }
        start = end;
    }
    for (size_t k = 0; k < to.size(); ++k) {
        if (in_run[k]) {
            pairing[k] = static_cast<int32_t>(k);
        } else if (pairing[k] >= 0 && in_run[pairing[k]]) {
            pairing[k] = -1;
        }
    }
}

}  // namespace

void interpolate_matrix(const float from[12], const float to[12], float alpha, float out[12]) {
    SlotMotion m;
    std::memcpy(m.from, from, sizeof m.from);
    std::memcpy(m.to, to, sizeof m.to);
    m.blend = classify(from, to, false, m.from_pose, m.to_pose);
    blend(m, alpha, out);
}

std::vector<int32_t> match_draws(std::span<const DrawMotion> prev, std::span<const DrawMotion> curr) {
    auto movable = [](const DrawMotion& d) { return d.perspective && d.slots != 0 && d.slots <= kMotionSlots; };
    auto compatible = [](const DrawMotion& a, const DrawMotion& b) {
        return a.slots == b.slots && same_bounds(a.bounds, b.bounds);
    };
    struct Group {
        std::vector<int32_t> prev, curr;
    };
    std::unordered_map<uint64_t, Group> groups;
    for (size_t i = 0; i < prev.size(); ++i) {
        if (movable(prev[i])) groups[prev[i].key].prev.push_back(static_cast<int32_t>(i));
    }
    for (size_t i = 0; i < curr.size(); ++i) {
        if (!movable(curr[i])) continue;
        const auto it = groups.find(curr[i].key);
        if (it != groups.end()) it->second.curr.push_back(static_cast<int32_t>(i));
    }

    // Keys drawn once in both frames pair up directly. The newer matrix most of them share
    // (the camera of the static scene) gives the camera's motion between the frames.
    std::vector<int32_t> matches(curr.size(), -1);
    std::unordered_map<uint64_t, std::pair<uint32_t, int32_t>> cameras;  // matrix -> count, a draw of curr
    for (const auto& [key, group] : groups) {
        if (group.prev.size() != 1 || group.curr.size() != 1) continue;
        const int32_t i = group.prev[0], j = group.curr[0];
        if (!compatible(prev[i], curr[j])) continue;
        matches[j] = i;
        auto& camera = cameras[hash_floats(curr[j].matrices[0], 12, 0xCBF29CE484222325ull)];
        ++camera.first;
        camera.second = j;
    }
    Mat4d camera_motion{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    uint32_t best = 0;
    for (const auto& [hash, camera] : cameras) {
        if (camera.first <= best) continue;
        Mat4d inverse;
        if (!invert(affine(prev[matches[camera.second]].matrices[0]), inverse)) continue;
        const Mat4d motion = multiply(affine(curr[camera.second].matrices[0]), inverse);
        if (std::all_of(motion.begin(), motion.end(), [](double v) { return std::isfinite(v); })) {
            camera_motion = motion;
            best = camera.first;
        }
    }

    // How every pair moved, the camera's motion taken out: evidence for pair_moving_runs().
    std::vector<PairedMotion> paired;
    auto record = [&](uint64_t key, const Vec3& from, const Vec3& to) {
        const Vec3 moved{to[0] - from[0], to[1] - from[1], to[2] - from[2]};
        if (std::isfinite(length3(moved.data()))) paired.push_back({key, to, moved});
    };
    for (size_t j = 0; j < curr.size(); ++j) {
        if (matches[j] >= 0) record(curr[j].key, transform_point(camera_motion, center(prev[matches[j]])), center(curr[j]));
    }

    // Repeated keys (item boxes, wheels, crowds) pair up by position: their draw order
    // follows culling and depth sorting, which can shift or reorder it between frames.
    struct Spatial {
        uint64_t key;
        const Group* group;
        std::vector<Vec3> from, to;
        std::vector<double> to_gap;
        std::vector<int32_t> pairing;
    };
    std::vector<Spatial> spatial;
    std::vector<double> from_gap;
    for (const auto& [key, group] : groups) {
        const size_t n = group.prev.size(), m = group.curr.size();
        if (n == 0 || m == 0 || (n == 1 && m == 1)) continue;
        if (n > kMaxSpatialGroup || m > kMaxSpatialGroup) {
            // Too many to compare pairwise: by order of occurrence.
            for (size_t k = 0; k < std::min(n, m); ++k) {
                if (compatible(prev[group.prev[k]], curr[group.curr[k]])) matches[group.curr[k]] = group.prev[k];
            }
            continue;
        }
        // Positions in the newer frame's eye space; the older ones moved along with the camera.
        Spatial& s = spatial.emplace_back(Spatial{key, &group, std::vector<Vec3>(n), std::vector<Vec3>(m), {}, {}});
        for (size_t k = 0; k < n; ++k) s.from[k] = transform_point(camera_motion, center(prev[group.prev[k]]));
        for (size_t k = 0; k < m; ++k) s.to[k] = center(curr[group.curr[k]]);
        nearest_gaps(s.from, from_gap);
        nearest_gaps(s.to, s.to_gap);
        s.pairing.assign(m, -1);
        pair_nearest(s.from, s.to, from_gap, s.to_gap, s.pairing);
        for (size_t k = 0; k < m; ++k) {
            const int32_t a = s.pairing[k];
            if (a >= 0 && compatible(prev[group.prev[a]], curr[group.curr[k]])) record(key, s.from[a], s.to[k]);
        }
    }
    for (Spatial& s : spatial) {
        const Group& group = *s.group;
        if (group.prev.size() == group.curr.size() && !shifted_in_place(s.from, s.to, s.to_gap, s.pairing)) {
            pair_moving_runs(s.from, s.to, s.to_gap, s.key, paired, s.pairing);
        }
        for (size_t k = 0; k < s.pairing.size(); ++k) {
            if (s.pairing[k] < 0) continue;
            const int32_t i = group.prev[s.pairing[k]], j = group.curr[k];
            if (compatible(prev[i], curr[j])) matches[j] = i;
        }
    }
    return matches;
}

void prepare_motion(std::span<const DrawMotion> prev, std::span<const DrawMotion> curr,
                    std::span<const int32_t> matches, MotionPlan& plan) {
    plan.first.assign(curr.size(), -1);
    plan.corrections.clear();
    plan.motions.clear();
    plan.slots.clear();
    plan.interpolated = 0;
    plan.cut = false;
    if (matches.size() != curr.size()) return;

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
        const size_t first = plan.motions.size();
        plan.motions.resize(first + kMotionSlots);
        for (uint32_t s = 0; ok && s < b.slots; ++s) ok = prepare_slot(slot_sources[s], b, s, plan.motions[first + s]);
        if (!ok) {
            plan.motions.resize(first);
            continue;
        }
        for (uint32_t s = b.slots; s < kMotionSlots; ++s) plan.motions[first + s] = plan.motions[first];
        plan.slots.push_back(b.slots);
        plan.first[i] = static_cast<int32_t>(first);
        blocks.emplace(key, plan.first[i]);
        ++plan.interpolated;
    }
}

void evaluate_motion(MotionPlan& plan, float alpha) {
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    plan.corrections.resize(plan.motions.size());
    for (size_t block = 0; block < plan.slots.size(); ++block) {
        const size_t first = block * kMotionSlots;
        for (size_t k = first; k < first + plan.slots[block]; ++k) {
            const SlotMotion& m = plan.motions[k];
            if (!correction(m, alpha, plan.corrections[k])) plan.corrections[k] = m.newest;
        }
        std::fill(plan.corrections.begin() + static_cast<std::ptrdiff_t>(first + plan.slots[block]),
                  plan.corrections.begin() + static_cast<std::ptrdiff_t>(first + kMotionSlots), plan.corrections[first]);
    }
}

void plan_motion(std::span<const DrawMotion> prev, std::span<const DrawMotion> curr,
                 std::span<const int32_t> matches, float alpha, MotionPlan& plan) {
    if (alpha >= 1.0f) {
        prepare_motion(prev, curr, {}, plan);  // nothing moves
        return;
    }
    prepare_motion(prev, curr, matches, plan);
    evaluate_motion(plan, alpha);
}

}  // namespace redshell::gx
