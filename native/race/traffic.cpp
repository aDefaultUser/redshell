#include "traffic.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

#include "course_physics.hpp"
#include "physics_math.hpp"
#include "race_items.hpp"
#include "table_trig.hpp"

namespace native::race {
namespace {

using course::math::inverseRoot;
using course::math::root;

constexpr Vec3 upAxis{0, 1, 0};  // RKSystem_ey

// EGG::Vector3f: squared length as (x^2 + y^2) + z^2, normalise2 by the reciprocal square root
// (0x80243B6C), normalise returning the length.
float squaredLength(Vec3 v) { return (v.x * v.x + v.y * v.y) + v.z * v.z; }
float magnitude(Vec3 v) { return root(squaredLength(v)); }
Vec3 normalise2(Vec3 v) {
    const float s = squaredLength(v);
    return s > 0 ? v * inverseRoot(s) : v;
}
float normalise(Vec3& v) {
    const float n = magnitude(v);
    if (n > 0) v = v * (1.f / n);
    return n;
}
Vec3 mix(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }  // 0x806D93A8

// Rail controls a tenth of the neighbouring chord from a point (0x806EE408, 0x806EE4B8).
constexpr float tension = .1f;
Vec3 leading(Vec3 before, Vec3 at, Vec3 after) {
    const Vec3 d = after - before;
    return at + normalise2(d) * (magnitude(d) * tension);
}
Vec3 trailing(Vec3 at, Vec3 to, Vec3 after) {
    const Vec3 d = at - after;
    return to + normalise2(d) * (magnitude(d) * tension);
}
constexpr unsigned samples = 10;  // chord samples per smooth segment

// ObjFlow.bin rows (0x74 bytes after a count): id, class name at +2, resource at +0x22, the
// collision kind at +0x6a and its three sizes after it.
struct FlowRow {
    std::uint16_t id{};
    std::string name;
    std::uint16_t collision{};
    std::array<std::int16_t, 3> size{};
};
std::vector<FlowRow> readFlow(std::span<const std::uint8_t> flow) {
    std::vector<FlowRow> rows;
    if (flow.size() < 2) return rows;
    const auto half = [&](std::size_t at) { return std::uint16_t(flow[at] << 8 | flow[at + 1]); };
    const unsigned count = half(0);
    for (unsigned i = 0; i < count && 2 + 0x74 * std::size_t(i + 1) <= flow.size(); ++i) {
        const std::size_t at = 2 + 0x74 * std::size_t(i);
        FlowRow row;
        row.id = half(at);
        for (std::size_t c = at + 2; c < at + 0x22 && flow[c]; ++c) row.name.push_back(char(flow[c]));
        row.collision = half(at + 0x6a);
        for (unsigned k = 0; k < 3; ++k) row.size[k] = std::int16_t(half(at + 0x6c + 2 * k));
        rows.push_back(row);
    }
    return rows;
}

// Margins of an object convex hull, the base collision default 70 that 0x808364E0 loads from
// 0x808ACB10 (0x808ACAF0 beside it is the GJK double epsilon), and of the kart hull (0x8081D090).
constexpr float boxMargin = 70, kartMargin = 70;
// The extra capsule along a car or truck (806D7AF8) and the collision centre (806D7CF8).
struct Body {
    float centre, capsuleRadius, capsuleHalf, rearDistance;
};
constexpr Body bodies[2] = {{100, 150, 200, 1500}, {300, 190, 500, 1600}};
const Body& body(TrafficKind kind) { return bodies[kind == TrafficKind::truck]; }
// The fixed reach of each kind in the object director's broad search, a bursting bomb car's too.
constexpr float searchReach[3] = {600, 1100, 400};  // car, truck, bomb
constexpr float kartSearchMargin = 25;
constexpr float blastRadius = 1250;               // 0x808C5874
constexpr unsigned blastFrames = 46, lateBlast = 32, respawnFrame = 300;  // +0x164, +0x162, 0x808C586C

// ---------------------------------------------------------------- convex distance

struct D3 {
    double x{}, y{}, z{};
    D3 operator+(D3 b) const { return {x + b.x, y + b.y, z + b.z}; }
    D3 operator-(D3 b) const { return {x - b.x, y - b.y, z - b.z}; }
    D3 operator*(double s) const { return {x * s, y * s, z * s}; }
};
double dotd(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
D3 wide(Vec3 v) { return {v.x, v.y, v.z}; }

// The closest point to the origin of a simplex of up to four points, keeping only the points
// that span it.
D3 reduce(std::array<D3, 4>& simplex, unsigned& count) {
    double best = std::numeric_limits<double>::infinity();
    D3 point{};
    unsigned bestMask = 1;
    for (unsigned mask = 1; mask < 1u << count; ++mask) {
        std::array<unsigned, 4> pick{};
        unsigned k = 0;
        for (unsigned i = 0; i < count; ++i)
            if (mask >> i & 1) pick[k++] = i;
        const D3 o = simplex[pick[0]];
        const unsigned m = k - 1;
        std::array<D3, 3> e{};
        for (unsigned a = 0; a < m; ++a) e[a] = simplex[pick[a + 1]] - o;
        std::array<std::array<double, 4>, 3> g{};
        for (unsigned a = 0; a < m; ++a) {
            for (unsigned b = 0; b < m; ++b) g[a][b] = dotd(e[a], e[b]);
            g[a][m] = -dotd(o, e[a]);
        }
        bool singular = false;
        for (unsigned c = 0; c < m && !singular; ++c) {
            unsigned pivot = c;
            for (unsigned r = c + 1; r < m; ++r)
                if (std::abs(g[r][c]) > std::abs(g[pivot][c])) pivot = r;
            if (std::abs(g[pivot][c]) < 1e-12) singular = true;
            std::swap(g[c], g[pivot]);
            for (unsigned r = 0; r < m && !singular; ++r) {
                if (r == c) continue;
                const double f = g[r][c] / g[c][c];
                for (unsigned q = c; q <= m; ++q) g[r][q] -= f * g[c][q];
            }
        }
        if (singular) continue;
        double rest = 1;
        D3 p = o;
        bool inside = true;
        for (unsigned a = 0; a < m; ++a) {
            const double w = g[a][m] / g[a][a];
            inside = inside && w > 0;
            rest -= w;
            p = p + e[a] * w;
        }
        if (!inside || rest <= 0) continue;
        if (const double d = dotd(p, p); d < best) best = d, point = p, bestMask = mask;
    }
    unsigned k = 0;
    for (unsigned i = 0; i < count; ++i)
        if (bestMask >> i & 1) simplex[k++] = simplex[i];
    count = k;
    return point;
}

// Distance between the convex hulls of two point sets by GJK, and the closest offset of a
// from b (pointing towards a).
double hullGapVector(std::span<const D3> a, std::span<const D3> b, D3& offset) {
    const auto support = [&](D3 d) {
        D3 pa = a[0], pb = b[0];
        for (const D3 p : a)
            if (dotd(p, d) < dotd(pa, d)) pa = p;
        for (const D3 q : b)
            if (dotd(q, d) > dotd(pb, d)) pb = q;
        return pa - pb;
    };
    std::array<D3, 4> simplex{a[0] - b[0]};
    unsigned count = 1;
    D3 v = simplex[0];
    for (int iteration = 0; iteration < 64; ++iteration) {
        const double vv = dotd(v, v);
        if (vv < 1e-12) break;
        const D3 w = support(v);
        if (vv - dotd(v, w) <= 1e-9 * vv) break;
        if (count == 4) break;
        simplex[count++] = w;
        v = reduce(simplex, count);
        if (count == 4) break;  // the origin lies inside
    }
    offset = v;
    return std::sqrt(dotd(v, v));
}

}  // namespace

// ---------------------------------------------------------------- rail

RailFollower::RailFollower(const ObjectRoute& path, float speedBase)
    : smooth(path.smooth), pingPong(!path.cyclic), base(speedBase) {
    for (const auto& p : path.points) route.push_back({p.position, p.setting1, p.setting2});
    const int n = count();
    if (n < 2) return;
    const int m = pingPong ? n - 1 : n;
    segments.resize(std::size_t(m));
    const auto point = [&](int i) { return route[std::size_t(((i % n) + n) % n)].position; };
    if (!smooth) {
        // 806EF9B4: chord lengths and directions, with a closing chord on a cyclic route.
        for (int i = 0; i < m; ++i) {
            auto& s = segments[std::size_t(i)];
            s.direction = point(i + 1) - point(i);
            s.length = normalise(s.direction);
            s.inverse = s.length > 0 ? 1.f / s.length : 0;
            total += s.length;
        }
    } else {
        // 806EDA04: a cyclic route's ends join smoothly; a turning route eases off its ends by a
        // quarter of the end chord.
        for (int i = 0; i < m; ++i) {
            auto& s = segments[std::size_t(i)];
            s.p0 = point(i);
            s.p3 = point(i + 1);
            s.c1 = pingPong && i == 0 ? point(0) + (point(1) - point(0)) * (1.f / 4) : leading(point(i - 1), point(i), point(i + 1));
            s.c2 = pingPong && i == m - 1 ? point(n - 1) + (point(n - 2) - point(n - 1)) * (1.f / 4)
                                          : trailing(point(i), point(i + 1), point(i + 2));
            // 806EE56C: ten chords between eleven samples, kept as fractions of their sum.
            std::array<Vec3, samples + 1> q{};
            for (unsigned j = 0; j <= samples; ++j) q[j] = bezier(s, .1f * float(j));
            float sum = 0;
            for (unsigned j = 0; j < samples; ++j) {
                estimates.push_back(sum);
                sum += magnitude(q[j] - q[j + 1]);
            }
            if (sum > 0)
                for (unsigned j = 0; j < samples; ++j) estimates[estimates.size() - 1 - j] /= sum;
            s.length = sum;
            s.inverse = sum > 0 ? 1.f / sum : 0;
            total += sum;
        }
    }
    start(0);
}

std::uint16_t RailFollower::flag(int point) const {
    return point >= 0 && point < count() ? route[std::size_t(point)].setting2 : 0xffff;
}

Vec3 RailFollower::bezier(const Segment& s, float u) const {
    // 0x806EE72C
    const float v = 1 - u, uu = u * u, vv = v * v;
    return ((s.p0 * (vv * v) + s.c1 * ((3 * u) * vv)) + s.c2 * ((3 * uu) * v)) + s.p3 * (uu * u);
}

Vec3 RailFollower::tangent(const Segment& s, float u) const {
    // 0x806EF454: the derivative's polynomial terms, normalised, reversed when moving back.
    const Vec3 a = ((s.p0 * -1.f + s.c1 * 3.f) - s.c2 * 3.f) + s.p3;
    const Vec3 b = (s.p0 * 3.f - s.c1 * 6.f) + s.c2 * 3.f;
    const Vec3 c = s.p0 * -3.f + s.c1 * 3.f;
    const Vec3 d = normalise2(((a * 3.f) * (u * u) + (b * 2.f) * u) + c);
    return ahead ? d : d * -1.f;
}

// 0x806EF0F8: the curve parameter for a fraction of the current segment's chord length.
float RailFollower::reparameterise(float u) const {
    const std::size_t from = std::size_t(ahead ? cur : following) * samples;
    if (from + samples > estimates.size()) return 0;
    unsigned index = 0;
    float part = 0;
    for (unsigned j = 0; j + 1 < samples; ++j) {
        const float a = estimates[from + j], b = estimates[from + j + 1];
        if (a <= u && u < b) part = (u - a) / (b - a), index = j;
    }
    if (const float last = estimates[from + samples - 1]; last <= u && u <= 1)
        index = samples - 1, part = (u - last) / (1 - last);
    return .1f * float(index) + .1f * part;
}

const RailFollower::Segment& RailFollower::stepSegment() const {
    return segments[std::size_t(ahead ? cur : following)];
}

// A zero chord takes no fraction: advance() passes it on the next update.
float RailFollower::linearStep() const {
    const float d = magnitude(chord);
    return d > 0 ? speed / d : 0;
}

void RailFollower::start(unsigned point) {
    const int n = count();
    if (n < 2 || int(point) >= n) return;
    const int p = int(point);
    t = 0;
    ended = false;
    speed = base;
    if (smooth) {
        // 806EE924
        if (p == n - 1 && pingPong) {
            cur = p, following = p - 1, ahead = false;
        } else {
            cur = p, following = p + 1 == n ? 0 : p + 1, ahead = true;
        }
        if (const Vec3 d = tangent(stepSegment(), 0); squaredLength(d) > 0) heading = d;
        step = speed * stepSegment().inverse;
        at = route[std::size_t(cur)].position;
    } else {
        // 806EFEAC: starting on the last point of a cyclic route heads for the one before it.
        if (p == n - 1) {
            cur = p, following = p - 1, ahead = !pingPong;
        } else {
            cur = p, following = p + 1, ahead = true;
        }
        at = route[std::size_t(cur)].position;
        chord = route[std::size_t(following)].position - at;
        if (squaredLength(chord) > 0) heading = normalise2(chord);
        step = linearStep();
    }
}

void RailFollower::setSpeed(float value) {
    // 806EFFF4, 806EEB94
    speed = value;
    if (count() < 2) return;
    step = smooth ? value * stepSegment().inverse : linearStep();
}

bool RailFollower::atEnd() const {
    const int n = count();
    if (!pingPong) return following == n;
    return (ahead && following == n) || (!ahead && following == -1);
}

void RailFollower::turnAtEnd() {
    if (ahead)
        ahead = false, following -= 2;
    else
        ahead = true, following += 2;
}

// 0x806F0610: carry the distance past the point onto the next chord.
void RailFollower::linearTransition() {
    const int n = count();
    const float rest = (t - 1) * magnitude(chord);
    const int d = ahead ? 1 : -1;
    cur += d, following += d;
    if (!pingPong) {
        if (following == n) following = 0;
        if (cur == n) cur = 0;
    }
    // At a turning end the chord would leave the route; the end check discards it.
    if (following >= 0 && following < n && cur >= 0 && cur < n) {
        const float next = magnitude(route[std::size_t(following)].position - route[std::size_t(cur)].position);
        t = next > 0 ? rest / next : 0;
    }
    if (atEnd()) t = 0;
    if (t > 1) t = .99f;
}

// 0x806EF664: the same, in chord lengths of the two smooth segments.
void RailFollower::smoothTransition() {
    const int n = count();
    const float rest = t - 1;
    const auto length = [&](int i) { return segments[std::size_t(i)].length; };
    const auto inverse = [&](int i) { return segments[std::size_t(i)].inverse; };
    if (pingPong) {
        if (following == 0 || following == n - 1)
            t = 0;
        else if (!ahead)
            t = rest * length(cur - 1) * inverse(following - 1);
        else
            t = rest * length(cur) * inverse(following);
    } else {
        t = rest * length(cur) * inverse(following);
    }
    if (t > 1) t = .99f;
    const int d = ahead ? 1 : -1;
    cur += d, following += d;
    if (!pingPong) {
        if (following == n) following = 0;
        if (cur == n) cur = 0;
    }
}

int RailFollower::advance() {
    const int n = count();
    if (n < 2) return 0;
    if (ended) {
        at = route.back().position;
        return 2;
    }
    if (smooth) {
        // 806EEBEC: the position follows the fraction from before this step.
        const float u = reparameterise(ahead ? t : 1 - t);
        at = bezier(stepSegment(), u);
        if (const Vec3 d = tangent(stepSegment(), u); squaredLength(d) > 0) heading = d;
        t += step;
        if (!(t > 1) && stepSegment().length > 0) return 0;
        smoothTransition();
        int result = 1;
        if (atEnd()) {
            result = 2;
            if (pingPong) turnAtEnd();
        }
        step = speed * stepSegment().inverse;
        return result;
    }
    // 806F0050: the position takes this step, past the point if it overshoots.
    t += step;
    const Vec3 from = route[std::size_t(cur)].position, to = route[std::size_t(following)].position;
    at = from * (1 - t) + to * t;
    if (!(t > 1) && squaredLength(chord) > 0) return 0;
    linearTransition();
    int result = 1;
    if (atEnd()) {
        result = 2;
        if (pingPong) turnAtEnd();
    }
    chord = route[std::size_t(following)].position - route[std::size_t(cur)].position;
    step = linearStep();
    if (squaredLength(chord) > 0) heading = normalise2(chord);
    return result;
}

// 806F02EC with 806F041C, and 806EEEBC with 806EEFA0.
RailFollower::Sample RailFollower::behind(float distance) const {
    const int n = count();
    if (n < 2) return {at, heading};
    const int m = int(segments.size());
    int index = 0;
    float part = 0;
    if (ahead) {
        float along = t * segments[std::size_t(cur)].length;
        if (distance <= along) {
            index = cur, part = (along - distance) * segments[std::size_t(cur)].inverse;
        } else {
            for (int k = 0; k < n; ++k) {
                int i = cur - 1;
                if (i == -1) i = n - 1;
                i -= k;
                if (i < 0) i += n;
                // A turning route has no closing chord; the search stops at its start.
                if (i >= m) break;
                along = along + segments[std::size_t(i)].length;
                if (distance <= along) {
                    index = i, part = (along - distance) * segments[std::size_t(i)].inverse;
                    break;
                }
            }
        }
    }
    const int after = index + 1 == n ? 0 : index + 1;
    if (!smooth)
        return {route[std::size_t(index)].position * (1 - part) + route[std::size_t(after)].position * part,
                segments[std::size_t(std::min(index, m - 1))].direction};
    const float u = reparameterise(ahead ? part : 1 - part);
    const auto& s = segments[std::size_t(std::min(ahead ? index : after, m - 1))];
    return {bezier(s, u), tangent(s, u)};
}

float RailFollower::travelled() const {
    float along = 0;
    const int m = int(segments.size());
    const int segment = ahead ? cur : following;
    for (int i = 0; i < std::min(segment, m); ++i) along += segments[std::size_t(i)].length;
    if (segment >= 0 && segment < m) along += (ahead ? t : 1 - t) * segments[std::size_t(segment)].length;
    return along;
}

// ---------------------------------------------------------------- traffic

namespace {

// 0x806B3CA4: the up axis of a frame looking along a direction.
Vec3 lookUp(Vec3 f) {
    float y = f.y;
    if (std::abs(y) < .001f) y = .001f;
    const Vec3 along{f.x, y, f.z};
    const Vec3 level = normalise2({f.x, 0, f.z});
    const Vec3 side = y <= 0 ? cross(level, along) : -cross(level, along);
    return cross(along, normalise2(side));
}

int kartAction(int reaction) {
    // The kart reaction handlers (0x808B5524) for the reactions traffic gives.
    switch (reaction) {
        case 9: return 0;
        case 10: return 1;
        case 25: return 5;
        case 30: return 14;
        case 32: return 7;
        default: return -1;
    }
}

}  // namespace

bool Traffic::covers(std::uint16_t id) { return id == carId || id == truckId || id == bombId; }
bool Traffic::present(const CourseObject& object) { return covers(object.id) && (object.presence & 1); }
bool Traffic::highwayManager(bool retro, unsigned courseId, bool hasCarBody, bool hasTruck) {
    return retro ? hasCarBody && hasTruck : courseId == 10;
}

std::array<std::int16_t, 4> Traffic::Table::row(std::uint16_t id) const {
    if (id >= map.size() || map[id] < 0 || std::size_t(map[id]) >= rows.size()) return {};
    return rows[std::size_t(map[id])];
}

Traffic::Traffic(const CourseRoute& route, std::span<const std::uint8_t> objFlow,
                 std::span<const std::uint8_t> hitKart, std::span<const std::uint8_t> hitKartObj, TrafficRules rules,
                 const course::CoursePhysics* course)
    : managed(rules.manager) {
    const auto flow = readFlow(objFlow);
    const auto byName = [&](std::string_view name) -> std::uint16_t {
        const auto row = std::ranges::find(flow, name, &FlowRow::name);
        return row == flow.end() ? 0xffff : row->id;
    };
    for (const auto& row : flow) {
        const int k = row.id == carId ? 0 : row.id == truckId ? 1 : row.id == bombId ? 2 : -1;
        if (k >= 0) shapes[std::size_t(k)] = {row.collision, {float(row.size[0]), float(row.size[1]), float(row.size[2])}};
    }
    // GeoHitTable: rows of an id and one reaction per kart column, then an id to row map.
    const auto table = [](std::span<const std::uint8_t> data) {
        Table result;
        if (data.size() < 4) return result;
        const auto half = [&](std::size_t at) { return std::int16_t(data[at] << 8 | data[at + 1]); };
        const unsigned rows = std::uint16_t(half(0)), columns = std::uint16_t(half(2));
        const std::size_t stride = 2 + 2 * std::size_t(columns), mapAt = 4 + rows * stride;
        if (columns < 4 || data.size() < mapAt) return result;
        for (unsigned r = 0; r < rows; ++r) {
            std::array<std::int16_t, 4> values{};
            for (unsigned c = 0; c < 4; ++c) values[c] = half(4 + r * stride + 2 + 2 * c);
            result.rows.push_back(values);
        }
        for (std::size_t at = mapAt; at + 1 < data.size(); at += 2) result.map.push_back(half(at));
        return result;
    };
    kartTable = table(hitKart);
    kartObjTable = table(hitKartObj);
    immunity.fill(600);

    normals.resize(route.objectRoutes.size());
    for (std::size_t row = 0; row < route.objects.size(); ++row) {
        const auto& object = route.objects[row];
        if (!present(object) || (rules.timeTrial && object.id == bombId)) continue;
        const std::string where = "row " + std::to_string(row) + ": ";
        if (object.route >= route.objectRoutes.size() || route.objectRoutes[object.route].points.size() < 2) {
            notes.push_back(where + "no route " + std::to_string(object.route));
            continue;
        }
        const auto& path = route.objectRoutes[object.route];
        const unsigned first = object.settings[0];
        if (first >= path.points.size()) {
            // The original reads past the route here; such a vehicle is left out.
            notes.push_back(where + "starting point " + std::to_string(first) + " outside route " +
                            std::to_string(object.route) + " of " + std::to_string(path.points.size()));
            continue;
        }
        // 806D5EE4 and 806D6B14. The interpolator's base speed is the first setting, as for
        // every route object; the starting point's flag picks the second or third setting.
        Vehicle v(path, float(std::int16_t(object.settings[0])));
        v.kind = object.id == carId ? TrafficKind::car : object.id == truckId ? TrafficKind::truck : TrafficKind::bomb;
        v.row = std::uint16_t(row);
        v.objectId = object.id;
        v.dummyId = byName(v.kind == TrafficKind::car     ? "car_body_dummy"
                           : v.kind == TrafficKind::truck ? "kart_truck_dummy"
                                                          : "K_bomb_car_dummy");
        const auto variant = std::int16_t(object.settings[3]);
        v.variant = v.kind == TrafficKind::bomb ? 0 : variant >= 0 && variant <= 2 ? std::uint8_t(variant) : 255;
        // 806D6D60: 20 degrees for a truck, 40 for the others.
        v.swipeCosine = course::trig::cosIndex(.711111128f * (v.kind == TrafficKind::truck ? 20.f : 40.f));
        v.scale = v.baseScale = object.scale;
        v.slow = float(std::int16_t(object.settings[1]));
        v.fast = float(std::int16_t(object.settings[2]));
        v.route = object.route;
        v.rail.start(first);
        if (const auto f = v.rail.flag(int(first)); f == 1)
            v.rail.setSpeed(v.fast);
        else if (f == 0)
            v.rail.setSpeed(v.slow);
        const auto a = v.rail.flag(v.rail.current()), b = v.rail.flag(v.rail.next());
        if (a == 0 && b == 1) v.pending = 1;
        if (a == 1 && b == 0) v.pending = 2;
        v.speed = v.rail.baseSpeed();
        v.position = v.rail.position();
        v.velocity = v.rail.direction() * v.speed;
        if (v.kind == TrafficKind::bomb && normals[object.route].empty()) {
            // 806ECCC0: the floor normal under each route point, or up without a floor.
            for (const auto& p : path.points) {
                Vec3 n = upAxis;
                if (course) {
                    const course::Position3 at{p.position.x, p.position.y, p.position.z};
                    const auto contact = course->sphere(at, at, 100, course::CoursePhysics::floorMask);
                    if ((contact.types & course::CoursePhysics::floorMask) && contact.floorDepth > 0)
                        n = {contact.floorNormal[0], contact.floorNormal[1], contact.floorNormal[2]};
                }
                normals[object.route].push_back(n);
            }
        }
        vehicles.push_back(std::move(v));
    }
}

void Traffic::updateState(Vehicle& v) {
    // The state table at 0x808C5894: cruise, then 806D7D70 and 806D7E0C step the speed by 200
    // towards the next setting and cruise again once past it.
    if (v.pending >= 0) v.state = v.pending, v.pending = -1;
    if (v.state == 1) {
        v.speed += 200;
        if (v.fast < v.speed) v.speed = v.fast, v.pending = 0;
    } else if (v.state == 2) {
        v.speed -= 200;
        if (v.speed < v.slow) v.speed = v.slow, v.pending = 0;
    } else {
        return;
    }
    v.rail.setSpeed(v.speed);
    v.velocity = v.rail.direction() * v.speed;
}

// 806D9000: a car or truck faces from a point behind it along the route to the route point
// and sits halfway between; a bomb car rides the route point, tilted to the floor.
void Traffic::pose(Vehicle& v) {
    const Vec3 at = v.rail.position();
    if (v.kind == TrafficKind::bomb) {
        const auto& floor = normals[v.route];
        Vec3 n = upAxis;
        const auto a = std::size_t(v.rail.current()), b = std::size_t(v.rail.next());
        if (a < floor.size() && b < floor.size()) {
            const float t = v.rail.fraction();
            n = floor[a] * (1 - t) + floor[b] * t;
            if (squaredLength(n) <= 1.1920929e-7f) n = upAxis;
        }
        n = normalise2(n);
        v.forward = normalise2(mix(v.forward, v.rail.direction(), .1f));
        v.position = at;
        v.up = normalise2(mix(v.up, n, .1f));
        return;
    }
    const float reach = body(v.kind).rearDistance * v.scale.z * .5f;
    const Vec3 to = normalise2(at - v.rail.behind(reach).position);
    v.forward.x = v.forward.x + .1f * (to.x - v.forward.x);
    v.forward.z = v.forward.z + .1f * (to.z - v.forward.z);
    v.forward.y = to.y;
    v.forward = normalise2(v.forward);
    v.position = at - (v.forward * reach) * .5f;
    if (v.forward.y <= -.05f) v.position = v.position - upAxis * 5.f;
    v.up = lookUp(v.forward);
}

// 806D827C, condensed: a knocked car or truck keeps to its route while it hops 100 up under a
// gravity of 3 and rolls 390 degrees, then bounces at three tenths of that and rolls back the
// excess before driving on. Its collision is off meanwhile.
void Traffic::fly(Vehicle& v) {
    pose(v);
    const float f = float(v.frame);
    const bool second = f >= v.hopTime;
    const float g = second ? f - v.hopTime : f;
    const float rise = second ? 30.f : 100.f;
    const float hop = rise * g - g * 1.5f * g;
    const float degrees = second ? v.hopTime * v.hopRate - g * 30.f / (.3f * v.hopTime) : f * v.hopRate;
    const float radians = degrees * .0174532924f;
    const Vec3 side = normalise2(cross(v.up, v.forward));
    v.up = normalise2(v.up * std::cos(radians) + side * std::sin(radians));
    v.position.y = v.lift + std::max(hop, 0.f);
    if (second && hop < 0) {
        v.knocked = false;
        pose(v);
    }
    ++v.frame;
}

void Traffic::knock(Vehicle& v) {
    if (v.knocked || v.exploding) return;
    v.knocked = true;
    v.frame = 0;
    v.lift = v.position.y;
    v.hopTime = (2 * 100.f) / 3;  // 0x808C5848, 0x808C584C
    v.hopRate = 390 / v.hopTime;  // 0x808A0110
}

void Traffic::explode(Vehicle& v) {
    // 806D7F58: the bomb car hides and its sphere grows to the blast radius for 46 updates.
    if (v.exploding) return;
    v.exploding = true, v.burst = true, v.hidden = true;
    v.frame = 0, v.shownAt = 0;
    v.blastAt = v.position;
    const float grown = shapes[2].size[0] > 0 ? blastRadius / shapes[2].size[0] : 1;
    v.scale = {grown, grown, grown};
}

// 806D8B5C and 806D8DE8: after the blast the bomb car waits out of sight, grows back at its
// route position from update 300 and collides again five updates after it is whole.
void Traffic::explodeStep(Vehicle& v) {
    const float f = float(v.frame);
    if (v.frame >= respawnFrame && !v.shownAt) {
        const float g = f - float(respawnFrame);
        v.hidden = false;
        const float wobble = 1.5f * v.baseScale.x * course::trig::sinIndex(course::trig::indexPerRadian *
                                                                          ((6.28318548f * g) / (4 * 10.f)));
        if (g <= 10 || v.baseScale.x < wobble) {
            v.scale.x = std::min(v.baseScale.x, v.scale.x + .1f);
            v.scale.z = v.scale.x;
            v.scale.y = wobble;
        } else {
            v.shownAt = v.frame;
            v.scale = v.baseScale;
        }
    }
    if (v.shownAt && float(v.shownAt) + 5 < f) {
        v.exploding = false;
        v.scale = v.baseScale;
    }
    if (v.frame >= blastFrames && v.burst) {
        v.burst = false;
        v.scale = {0, 0, 0};
    }
    if (!v.burst) pose(v);
    ++v.frame;
}

void Traffic::advance() {
    for (auto& v : vehicles) {
        updateState(v);
        if (v.rail.advance() == 1) {
            // 806D6ECC: the flags of the two points about the new segment pick a speed change.
            const auto a = v.rail.flag(v.rail.current()), b = v.rail.flag(v.rail.next());
            if (a == 0 && b == 1) v.pending = 1;
            if (a == 1 && b == 0) v.pending = 2;
        }
        if (v.exploding)
            explodeStep(v);
        else if (v.knocked)
            fly(v);
        else
            pose(v);
    }
    if (!managed) return;
    blastOthers();
    // 806D50AC: a racer touched this update starts 200 updates of immunity, counted to 600.
    for (std::size_t i = 0; i < immunity.size(); ++i) {
        const bool touched = std::ranges::any_of(vehicles, [&](const Vehicle& v) { return v.touched[i]; });
        if (touched && immunity[i] > 199) immunity[i] = 0;
    }
    for (auto& v : vehicles) v.touched.fill(false);
    for (int& count : immunity) count = std::min(count + 1, 600);
}

// 806D345C: a bursting bomb car throws the traffic near it, on its route or within reach.
void Traffic::blastOthers() {
    for (const auto& bomb : vehicles) {
        if (!bomb.exploding || !bomb.burst) continue;
        for (auto& other : vehicles) {
            if (&other == &bomb || other.knocked || other.exploding) continue;
            const Vec3 apart = bomb.blastAt - other.position;
            bool near = squaredLength(apart) <= 1.4f * (blastRadius * blastRadius);
            if (!near && other.route == bomb.route) {
                const float length = bomb.rail.length();
                float gap = std::abs(other.rail.travelled() - bomb.rail.travelled());
                if (length > 0) gap = std::min(gap, length - gap);
                near = gap <= blastRadius;
            }
            if (!near) continue;
            if (other.kind == TrafficKind::bomb)
                explode(other);
            else
                knock(other);
        }
    }
}

course::Transform3 Traffic::transform(const Vehicle& v) const {
    // 0x806B41E0: up as given, forward made square to it, right from the two. Before the first
    // update the vehicle faces along its route.
    Vec3 forward = v.forward, up = v.up;
    if (squaredLength(forward) == 0) forward = v.rail.direction();
    if (squaredLength(forward) == 0) forward = {0, 0, 1};
    if (squaredLength(up) == 0) up = upAxis;
    const Vec3 z = normalise2(forward - up * dot(forward, up));
    const Vec3 x = cross(up, z), y = up;
    return {x.x, y.x, z.x, v.position.x, x.y, y.y, z.y, v.position.y, x.z, y.z, z.z, v.position.z};
}

// 80786A8C: the object director's broad search keeps a vehicle whose fixed reach overlaps the
// kart's on X and on Z, endpoints included. The kart's reach is 25 plus its scaled radius.
bool Traffic::reaches(const Vehicle& v, const TrafficRacer& racer) {
    const float vehicle = searchReach[std::size_t(v.kind)], kart = kartSearchMargin + racer.radius * racer.scale;
    const Vec3 at = v.position, k = racer.position;
    return !(at.z + vehicle < k.z - kart || at.z - vehicle > k.z + kart || at.x + vehicle < k.x - kart ||
             at.x - vehicle > k.x + kart);
}

bool Traffic::touches(const Vehicle& v, const TrafficRacer& racer, Vec3& push, bool& capsuleOnly) const {
    const auto& m = racer.pose;
    const Vec3 kart{m[3], m[7], m[11]};
    std::array<D3, 7> hull{};
    const auto local = hullPoints(racer.vehicle);
    for (std::size_t i = 0; i < local.size(); ++i) {
        const Vec3 p = local[i] * racer.scale;
        hull[i] = {double(m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3]), double(m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7]),
                   double(m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11])};
    }
    const auto points = std::span<const D3>(hull).first(local.size());
    const float reach = kartMargin * racer.scale;
    capsuleOnly = false;
    const auto& shape = shapes[std::size_t(v.kind)];
    if (v.kind == TrafficKind::bomb) {
        // A sphere (ObjFlow kind 1), grown to the blast while bursting.
        const float radius = shape.size[0] * v.scale.x;
        if (hullGap(m, racer.vehicle, racer.scale, v.position, radius) >= 0) return false;
        push = normalise2(kart - v.position);
        return true;
    }
    if (shape.kind != 3) return false;
    const auto& b = body(v.kind);
    const float ex = shape.size[0] * v.scale.x - boxMargin, ey = 2 * (shape.size[1] * v.scale.y - boxMargin),
                ez = shape.size[2] * v.scale.z - boxMargin;
    const auto pose = transform(v);
    const auto world = [&](Vec3 p) {
        return D3{double(pose[0] * p.x + pose[1] * p.y + pose[2] * p.z + pose[3]),
                  double(pose[4] * p.x + pose[5] * p.y + pose[6] * p.z + pose[7]),
                  double(pose[8] * p.x + pose[9] * p.y + pose[10] * p.z + pose[11])};
    };
    // 0x80833EEC: the box corners about its centre, shrunk by the hull margin.
    std::array<D3, 8> corners{};
    for (unsigned c = 0; c < 8; ++c)
        corners[c] = world({c & 1 ? -ex : ex, b.centre + (c & 2 ? -ey : ey), c & 4 ? -ez : ez});
    D3 offset{};
    if (hullGapVector(points, corners, offset) < double(reach + boxMargin)) {
        push = normalise2({float(offset.x), float(offset.y), float(offset.z)});
        if (squaredLength(push) == 0) push = normalise2(kart - v.position);
        return true;
    }
    // 0x80836334: the capsule's axis runs along the vehicle from its centre ahead. Its centre
    // offset and radius scale by X, its half length by Y.
    const Vec3 z{pose[2], pose[6], pose[10]};
    const Vec3 middle = v.position + z * (b.centre * v.scale.x);
    const float half = b.capsuleHalf * v.scale.y;
    const std::array<D3, 2> ends{wide(middle + z * half), wide(middle - z * half)};
    if (hullGapVector(points, ends, offset) < double(reach + b.capsuleRadius * v.scale.x)) {
        push = normalise2({float(offset.x), float(offset.y), float(offset.z)});
        capsuleOnly = true;
        return true;
    }
    return false;
}

std::vector<TrafficHit> Traffic::contacts(std::span<const TrafficRacer> racers, const course::ObjectPresence& presence) {
    std::vector<TrafficHit> hits;
    if (kartTable.rows.empty() || kartObjTable.rows.empty()) return hits;
    for (unsigned i = 0; i < racers.size() && i < immunity.size(); ++i) {
        const auto& racer = racers[i];
        if (!racer.active) continue;
        const unsigned column = std::min(racer.column, 3u);
        for (auto& v : vehicles) {
            // Collision is off while knocked away and after a blast until the bomb car is back.
            if (v.knocked || (v.exploding && !v.burst)) continue;
            if (!presence.collides(v.row, i) || !reaches(v, racer)) continue;
            Vec3 push{};
            bool capsuleOnly = false;
            if (!touches(v, racer, push, capsuleOnly)) continue;
            int reaction = kartTable.row(v.objectId)[column];
            int effect = kartObjTable.row(v.objectId)[column];
            // 806D7328
            bool decided = false;
            if (v.kind == TrafficKind::bomb) {
                if (v.exploding && v.frame > lateBlast && reaction == 32) reaction = 10;
                push = {};
            } else if (!capsuleOnly && normalise2(push).y > .9f) {
                reaction = 29;  // on the roof: carried, not hurt
                decided = true;
            }
            if (!decided) {
                if (managed && immunity[i] < 200) {
                    reaction = kartTable.row(v.dummyId)[column];
                    effect = kartObjTable.row(v.dummyId)[column];
                }
                if (effect == 0) {
                    if (reaction != 0 && reaction != 8) {
                        v.touched[i] = true;
                        const Vec3 ahead = normalise2({transform(v)[2], 0, transform(v)[10]});
                        const Vec3 toward = normalise2({racer.position.x - v.position.x, 0, racer.position.z - v.position.z});
                        if (dot(ahead, toward) < v.swipeCosine && !capsuleOnly) reaction = 25;
                        push = {};
                    }
                } else if (effect == 3 || effect == 5) {
                    if (reaction != 0) v.touched[i] = true;
                    if (v.kind == TrafficKind::bomb)
                        explode(v);
                    else
                        knock(v);
                }
            }
            if (reaction == 0) continue;
            const int id = kartAction(reaction);
            const Vec3 aside = id == action::sideSwipe ? knockDirection(push, v.velocity, racer.up) : Vec3{};
            hits.push_back({i, id, reaction, v.row, push, aside});
        }
    }
    return hits;
}

std::vector<TrafficView> Traffic::view() const {
    std::vector<TrafficView> views;
    views.reserve(vehicles.size());
    for (const auto& v : vehicles) {
        TrafficView view;
        view.row = v.row;
        view.kind = v.kind;
        view.variant = v.variant;
        const auto pose = transform(v);
        view.position = v.position;
        view.forward = {pose[2], pose[6], pose[10]};
        view.up = {pose[1], pose[5], pose[9]};
        view.scale = v.scale;
        view.visible = !v.hidden && v.variant != 255;
        view.blast = v.exploding && v.burst ? blastRadius : 0;
        views.push_back(view);
    }
    return views;
}

}  // namespace native::race
