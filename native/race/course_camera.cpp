#include "course_camera.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "dynamics.hpp"
#include "physics_math.hpp"

namespace native::course {
namespace {
using Vec = std::array<float, 3>;
using Data = std::span<const std::uint8_t>;
constexpr float rad = std::numbers::pi_v<float> / 180;
constexpr Vec vertical{0, 1, 0};

Vec operator+(Vec a, Vec b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec operator-(Vec a, Vec b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec operator*(Vec a, float b) { return {a[0] * b, a[1] * b, a[2] * b}; }
Vec cross(Vec a, Vec b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }

struct Reader {
    Data bytes;
    Data take(std::size_t n) {
        if (n > bytes.size()) throw std::runtime_error("Truncated race camera data");
        auto result = bytes.first(n);
        bytes = bytes.subspan(n);
        return result;
    }
    unsigned byte() { return take(1)[0]; }
    unsigned half() {
        auto b = take(2);
        return b[0] * 256u + b[1];
    }
    unsigned word() {
        auto hi = half();
        return hi * 65536u + half();
    }
    float number() {
        auto result = std::bit_cast<float>(word());
        if (!std::isfinite(result)) throw std::runtime_error("Invalid camera coordinate");
        return result;
    }
    Vec vec() { return {number(), number(), number()}; }
    std::string_view tag() { return {reinterpret_cast<const char*>(take(4).data()), 4}; }
};

struct Map {
    unsigned version{};
    Data starts, stage, cameras, paths;
    explicit Map(Data input) {
        Reader file{input};
        if (file.tag() != "RKMD") throw std::runtime_error("Missing course.kmp header");
        auto size = file.word(), count = file.half(), base = file.half();
        if (!count || base < 12 + 4 * count || base > size || size > input.size())
            throw std::runtime_error("Invalid course.kmp size");
        auto table = base - count * 4;
        if (table >= 16) version = Reader{input.subspan(table - 4)}.word();
        Reader sections{input.subspan(table, 4 * count)};
        std::vector<unsigned> offsets;
        for (unsigned i = 0; i < count; i++) {
            unsigned start = sections.word();
            if (start >= size - base) throw std::runtime_error("Bad course.kmp section offset");
            offsets.push_back(base + start);
        }
        std::sort(offsets.begin(), offsets.end());
        offsets.push_back(size);
        for (unsigned i = 0; i < count; i++) {
            Reader part{input.subspan(offsets[i], offsets[i + 1] - offsets[i])};
            auto tag = part.tag();
            if (tag == "KTPT") starts = part.bytes;
            if (tag == "STGI") stage = part.bytes;
            if (tag == "CAME") cameras = part.bytes;
            if (tag == "POTI") paths = part.bytes;
        }
    }
};

// The original trigonometric table stores each value and its increment to
// six decimal places. Lens projection interpolates both via a fused operation.
std::array<float, 2> interpolateAngle(float index, bool fused = false) {
    if (!std::isfinite(index) || std::abs(index) > 25600.f) throw std::runtime_error("Invalid camera angle");
    const float unit = std::abs(index);
    const double angle = (unsigned(unit) & 255) * (std::numbers::pi / 128);
    const float phase = unit - std::floor(unit);
    const auto quantize = [](double x) { return float(std::round(x * 1e6) / 1e6); };
    auto mix = [&](double a, double b) {
        const float value = quantize(a), step = quantize(b - a);
        return fused ? std::fma(phase, step, value) : value + phase * step;
    };
    const double next = angle + std::numbers::pi / 128;
    const float sine = mix(std::sin(angle), std::sin(next));
    return {index < 0 ? -sine : sine, mix(std::cos(angle), std::cos(next))};
}

std::array<float, 2> sineCosine(float degrees, bool fused = false) {
    return interpolateAngle(degrees * (256.f / 360), fused);
}

struct Rotation {
    Vec right, up, forward;
    explicit Rotation(Vec degrees) {
        const auto [sx, cx] = sineCosine(degrees[0]);
        const auto [sy, cy] = sineCosine(degrees[1]);
        const auto [sz, cz] = sineCosine(degrees[2]);
        right = {cz * cy, sz * cy, -sy};
        up = {cz * sy * sx - sz * cx, sz * sy * sx + cz * cx, cy * sx};
        forward = {cz * sy * cx + sz * sx, sz * sy * cx - cz * sx, cy * cx};
    }
    Vec rotate(Vec point) const { return right * point[0] + up * point[1] + forward * point[2]; }
};

GridSlot grid(const Map& map, unsigned slot, unsigned count) {
    if (count > 12 || slot >= count) throw std::out_of_range("Invalid starting grid slot");
    Reader starts{map.starts}, stage{map.stage};
    unsigned entries = 1;
    if (map.version >= 1831) {
        entries = starts.half();
        starts.take(2);
    }
    if (!entries) throw std::runtime_error("No start point in course.kmp");
    GridSlot result{starts.vec(), starts.vec()};
    // A field of one, as in Time Trials (RaceConfig modes 2 and 5 at 0x805362DC), takes the first
    // entry whatever its player index.
    if (map.version >= 1831 && count > 1) {
        unsigned first = starts.half();
        starts.take(2);
        if (first != 65535) {
            if (first == slot) return result;
            for (unsigned i = 1; i < entries; ++i) {
                GridSlot next{starts.vec(), starts.vec()};
                if (starts.half() == slot) return next;
                starts.take(2);
            }
        }
    }
    bool flipped = false, compact = false;
    if (!stage.bytes.empty() && stage.half()) {
        stage.take(3);
        flipped = stage.byte() == 1;
        compact = stage.byte() == 1;
    }
    // Lanes are in tenths of the grid half-width. A decreasing lane starts a new row.
    static constexpr int lanes[12][12] = {{0},
                                          {-5, 5},
                                          {-10, 0, 10},
                                          {-10, 5, -5, 10},
                                          {-10, 0, 10, -5, 5},
                                          {-10, -2, 6, -6, 2, 10},
                                          {-5, 5, -10, 0, 10, -5, 5},
                                          {-10, 0, 10, -5, 5, -10, 0, 10},
                                          {-10, -2, 6, -6, 2, 10, -10, -2, 6},
                                          {-10, 0, 10, -5, 5, -10, 0, 10, -5, 5},
                                          {-10, -2, 6, -6, 2, 10, -10, -2, 6, -6, 2},
                                          {-10, -2, 6, -6, 2, 10, -10, -2, 6, -6, 2, 10}};
    const int* lane = lanes[count - 1];
    unsigned row = 0;
    for (unsigned i = 1; i <= slot; i++) row += lane[i] < lane[i - 1];
    // The grid stretches along a line through pole at 25 or 30 degrees.
    // Keep the original two additions to preserve the world-coordinate rounding.
    const int pole = flipped ? -1 : 1;
    const auto [sine, cosine] = sineCosine(pole * (compact ? 25.f : 30.f));
    // 0x80514368 runs all of this even for a field of one, whose lane and row are zero, so the
    // rounding of the 800 offsets still moves that start off its entry. There the back and side
    // axes are the entry's quaternion (EGG::Quatf::setRPY) turning -z and -x (0x805147FC).
    Vec back, side;
    if (count == 1) {
        const auto& degrees = result.rotation;
        const auto turn = Orientation::fromRollPitchYaw(degrees[0] * rad, degrees[1] * rad, degrees[2] * rad);
        back = turn.rotate(Vec{0, 0, 1} * -1);
        side = turn.rotate(Vec{1, 0, 0} * -1);
    } else {
        const Rotation axes(result.rotation);
        back = axes.forward * -1;
        side = axes.right * -1;
    }
    const Vec intoRow = back * (-sine * (800.f * (10 + pole * lane[0]) / 10) / cosine);
    const float behind = 1200 * row + (compact ? 250 : 400) * (row / 2) + (compact ? 0 : 100) * ((row + 1) / 2);
    const Vec edge = (intoRow + back * behind - side * 800) + result.position;
    result.position = edge + (side * cosine + back * sine) * (800.f * (10 + pole * lane[slot]) / (10 * cosine));
    return result;
}
}  // namespace

GridSlot startingGrid(Data kmp, unsigned slot, unsigned count) { return grid(Map(kmp), slot, count); }

namespace {
using math::dot;
float length(Vec v) { return math::root(dot(v, v)); }

Vec normalized(Vec v) {
    const float len = length(v);
    return len > 0 ? v * (1.f / len) : v;
}

// The chase arm uses a fused length and a direct reciprocal square root.
// The axes in the final view use the separate operations in normalized().
Vec armDirection(Vec v) {
    const float square = math::squared(v);
    return square > 0 ? v * math::inverseRoot(square) : Vec{};
}

Vec rotated(Vec v, Vec axis, float angle) {
    const auto [s, w] = interpolateAngle(.5f * angle * float(128 / std::numbers::pi));
    const auto [x, y, z] = axis * s;
    const auto row = [&](float a, float b, float c) { return std::fma(c, v[2], a * v[0]) + b * v[1]; };
    return {row(1 - 2 * y * y - 2 * z * z, 2 * x * y - 2 * w * z, 2 * x * z + 2 * w * y),
            row(2 * x * y + 2 * w * z, 1 - 2 * x * x - 2 * z * z, 2 * y * z - 2 * w * x),
            row(2 * x * z - 2 * w * y, 2 * y * z + 2 * w * x, 1 - 2 * x * x - 2 * y * y)};
}

View lookAt(Vec eye, Vec target, float fov, float aspect) {
    const Vec forward = normalized(target - eye);
    const Vec side = normalized(cross(vertical, forward));
    const Vec cameraUp = normalized(cross(forward, side));
    const Vec back = normalized(eye - target);
    const Vec right = normalized(cross(cameraUp, back));
    const Vec up = normalized(cross(back, right));
    constexpr float near = 1.3f, far = 500000;
    if (!(fov > 0 && fov < 180)) throw std::runtime_error("Invalid race camera field of view");
    const auto [s, c] = sineCosine(fov * .5f, true);
    const float scale = c / s;
    View view{{}, {}, eye, target, cameraUp, fov, aspect, near, far};
    unsigned row = 0;
    for (const auto& v : {right, up, back}) {
        for (float value : v) view.view[row++] = value;
        view.view[row++] = -dot(v, eye);
    }
    view.projection = {
        scale / aspect, 0, 0, 0, 0, scale, 0, 0, 0, 0, -near / (far - near), -far * near / (far - near), 0, 0, -1, 0};
    return view;
}

struct Point {
    Vec position;
    float speed;
};

struct Route {
    std::vector<Point> points;
    float tension{};
};

struct Shot {
    unsigned next, route;
    float zoomSpeed, aimSpeed;
    Vec position;
    float zoomStart, zoomEnd;
    Vec aimStart, aimEnd;
    unsigned duration;
};

struct Sequence {
    std::vector<Route> routes;
    std::vector<Shot> shots;
    unsigned first{255}, duration{};

    explicit Sequence(const Map& map) {
        if (!map.paths.empty()) {
            Reader paths{map.paths};
            routes.resize(paths.half());
            paths.take(2);
            for (Route& route : routes) {
                const unsigned count = paths.half();
                route.tension = paths.byte() ? .1f : 0;
                paths.take(1);
                for (unsigned n = 0; n < count; ++n) {
                    route.points.push_back({paths.vec(), float(paths.half())});
                    paths.take(2);
                }
            }
        }
        if (map.cameras.empty() || map.version < 1920) return;
        Reader reader{map.cameras};
        shots.resize(reader.half());
        first = reader.byte();
        reader.take(1);
        for (Shot& shot : shots) {
            reader.take(1);
            shot.next = reader.byte();
            reader.take(1);
            shot.route = reader.byte();
            reader.take(2);
            shot.zoomSpeed = reader.half() * .01f;
            shot.aimSpeed = reader.half() * .01f;
            reader.take(2);
            shot.position = reader.vec();
            reader.take(12);
            shot.zoomStart = reader.number();
            shot.zoomEnd = reader.number();
            shot.aimStart = reader.vec();
            shot.aimEnd = reader.vec();
            shot.duration = unsigned(std::ceil(std::clamp(reader.number(), 1.f, 65535.f)));
        }
        if (shots.empty()) first = 255;
        // Some Retro Rewind stages link past their last camera (sfcMC1: shot 0 of 2 leads to 2).
        // The flyover ends there instead of reading outside the section.
        for (Shot& shot : shots)
            if (shot.next >= shots.size()) shot.next = 255;
        std::vector<bool> seen(shots.size());
        for (unsigned i = first; i != 255; i = shots[i].next) {
            if (i >= shots.size() || seen[i]) throw std::runtime_error("Invalid course opening sequence");
            seen[i] = true;
            const auto& shot = shots[i];
            duration += shot.duration;
            if (shot.route != 255 && (shot.route >= routes.size() || routes[shot.route].points.empty()))
                throw std::runtime_error("Invalid course camera path");
        }
    }
};

// Evaluate using arc length so the same movement speed applies through bends.
struct Curve {
    Vec a, b, c, d;
    float distance{}, inverse{};
    std::array<float, 11> fraction{};

    Vec evaluate(float t) const {
        const float u = 1 - t;
        return a * ((u * u) * u) + b * ((3 * t) * (u * u)) + c * ((3 * (t * t)) * u) + d * ((t * t) * t);
    }

    Vec point(float progress) const {
        unsigned i = 0;
        while (i < 9 && fraction[i + 1] <= progress) ++i;
        const float width = fraction[i + 1] - fraction[i];
        const float local = width > 0 ? (progress - fraction[i]) / width : 0;
        return evaluate(.1f * i + .1f * local);
    }

    void build(const Route& route, unsigned segment) {
        auto pos = [&](unsigned i) { return route.points[i].position; };
        auto tangent = [&](Vec v) {
            const float norm = dot(v, v);
            return norm > 0 ? v * math::inverseRoot(norm) * (math::root(norm) * route.tension) : Vec{};
        };
        a = pos(segment);
        d = pos(segment + 1);
        if (!route.tension) {
            distance = length(d - a);
        } else {
            b = a + (segment ? tangent(d - pos(segment - 1)) : (d - a) * .25f);
            c = d + (segment + 2 < route.points.size() ? tangent(a - pos(segment + 2)) : (a - d) * .25f);
            Vec previous = a;
            distance = 0;
            for (unsigned i = 1; i <= 10; ++i) {
                const Vec current = evaluate(.1f * i);
                distance += length(current - previous);
                fraction[i] = distance;
                previous = current;
            }
        }
        inverse = distance ? 1.f / distance : 0;
        if (route.tension) {
            if (distance) {
                for (float& f : fraction) f /= distance;
            }
            fraction.back() = 1;
        }
    }
};

struct Cursor {
    Curve curve{};
    unsigned segment{};
    float progress{};
    Vec eye{};
    bool finished{};

    Vec sample(const Route& route) {
        const auto& points = route.points;
        if (finished || points.size() < 2) return points.back().position;
        curve.build(route, segment);
        const float base = points[segment].speed;
        const float speed = base + (points[segment + 1].speed - base) * progress;
        if (route.tension) eye = curve.point(progress);
        if (!curve.distance)
            progress = 1;
        else
            progress += route.tension ? speed * curve.inverse : speed / curve.distance;
        if (!route.tension) eye = curve.a * (1 - progress) + curve.d * progress;
        if (progress >= 1) {
            if (segment + 2 == points.size()) {
                finished = true;
            } else {
                const float excess = (progress - 1) * curve.distance;
                curve.build(route, ++segment);
                progress = excess * curve.inverse;
                if (progress > 1) progress = .99f;
            }
        }
        return eye;
    }
};

struct Opening {
    Cursor cursor;
    unsigned index{}, time{};
    Vec offset{};
    float zoom{};

    View advance(const Sequence& sequence, float aspect) {
        const Shot& shot = sequence.shots[index];
        const Vec aim = shot.aimEnd - shot.aimStart;
        offset = offset + normalized(aim) * shot.aimSpeed;
        if (length(offset) > length(aim)) offset = aim;
        if (!time) zoom = shot.zoomStart;
        zoom += std::clamp(shot.zoomEnd - zoom, -shot.zoomSpeed, shot.zoomSpeed);
        const Vec eye = shot.route == 255 ? shot.position : cursor.sample(sequence.routes[shot.route]);
        const auto result = lookAt(eye, shot.aimStart + offset, zoom, aspect);
        // The final shot keeps moving during the outgoing transition.
        if (++time >= shot.duration + (shot.next == 255 ? 23 : 0)) {
            *this = {};
            index = shot.next;
        }
        return result;
    }
};

Route readPan(Data data, const GridSlot& gridSlot) {
    Reader reader{data};
    reader.take(4);
    const unsigned count = reader.half();
    if (count < 2 || count > 16) throw std::runtime_error("Invalid starting camera path");
    reader.take(2);
    Route route;
    route.tension = reader.number();
    const Vec scale = reader.vec();
    const Rotation turn(reader.vec());
    const Vec translation = reader.vec();
    const Rotation kart(gridSlot.rotation);
    Reader speeds{data};
    speeds.take(240);
    for (unsigned i = 0; i < count; ++i) {
        Vec point = reader.vec();
        for (unsigned j = 0; j < 3; ++j) point[j] *= scale[j];
        const Vec position = kart.rotate(turn.rotate(point) + translation) + gridSlot.position;
        route.points.push_back({position, speeds.number()});
    }
    return route;
}

struct Profile {
    float fov{55}, distance{640}, eyeHeight{340}, targetHeight{170}, origin{20};
    bool insideDrift{};

    Profile() = default;
    Profile(const Archive& common, unsigned vehicle, bool wide) {
        Reader stats{common.at("kartParam.bin")};
        if (vehicle >= 36 || vehicle >= stats.word()) throw std::out_of_range("Invalid camera vehicle ID");
        stats.take(vehicle * 396 + 4);
        insideDrift = stats.word() == 2;
        const unsigned weight = stats.word();
        if (weight > 2) throw std::runtime_error("Invalid camera weight class");
        Reader lens{common.at("kartCameraParam.bin")};
        lens.take(weight * 64 + (wide ? 16 : 0));
        fov = lens.number();
        distance = lens.number();
        eyeHeight = lens.number();
        targetHeight = lens.number();
        if (distance <= 0 || fov <= 0 || fov >= 168) throw std::runtime_error("Invalid camera profile");
        const bool bike = vehicle >= 18;
        Reader parts{common.at(bike ? "bikePartsDispParam.bin" : "kartPartsDispParam.bin")};
        if (vehicle % 18 >= parts.word()) throw std::runtime_error("Missing camera vehicle settings");
        parts.take(vehicle % 18 * (bike ? 176 : 336));
        origin = parts.number();
    }
};

struct Chase {
    struct Arm {
        Vec eye{};
        float slopeBlend{};
    };
    std::array<Arm, 2> arms{};
    Vec direction{}, previous{}, rearCorrection{};
    float fov{}, lensBoost{}, slopeOffset{}, aimProfile{100}, aimHeight{};
    float airLift{}, fallPitch{}, driftAngle{};
    unsigned airborne{};
    bool ready{};

    void start(const Profile& lens, const CameraPlayer& initial) {
        *this = {};
        fov = lens.fov;
        direction = initial.forward;
        previous = initial.position;
        for (unsigned i = 0; i < 2; ++i) {
            Vec offset = vertical * (lens.eyeHeight - lens.origin) + direction * (i ? lens.distance : -lens.distance);
            arms[i].eye = previous + armDirection((previous + offset) - previous) * lens.distance;
        }
        ready = true;
    }

    Vec update(const CameraPlayer& player, const Profile& lens, unsigned time) {
        if (!ready) start(lens, player);
        direction = direction + (player.forward - direction) * .35f;
        const Vec right = normalized(cross(vertical, direction));
        const Vec up = normalized(cross(direction, right));
        if (time <= 170) aimProfile += .05f * (lens.targetHeight - aimProfile);
        const float aim = (time <= 170 ? aimProfile : lens.targetHeight) - lens.origin;
        if (time == 0) {
            aimHeight = aim;
        } else {
            slopeOffset += .03f * (130 * std::abs(player.forward[1]) - slopeOffset);
            aimHeight += .2f * (aim + slopeOffset - aimHeight);
        }
        Vec target = player.position + vertical * aimHeight;
        const auto elevation = [](Vec v) {
            return 90 - float(std::acos(double(std::clamp(v[1], -1.f, 1.f)))) * 57.29578018f;
        };
        if (player.driftDirection) {
            driftAngle += (lens.insideDrift ? .5f : -.5f) * std::clamp(player.driftDirection, -1, 1);
            const float limit = 15 - .1f * std::min(0.f, elevation(direction));
            driftAngle = std::clamp(driftAngle, -limit, limit);
        } else {
            driftAngle -= std::clamp(driftAngle, -1.f, 1.f);
        }

        airborne = player.grounded ? 0 : airborne + 1;
        airLift = airborne > 20 ? std::min(airLift + 10, 300.f) : 0;
        const Vec movement = player.position - previous;
        for (unsigned i = 0; i < 2; ++i) {
            Arm& arm = arms[i];
            const float sign = i ? -1.f : 1.f;
            Vec facing = direction * sign;
            if (fallPitch) facing = rotated(facing, right * sign, fallPitch);
            if (driftAngle) facing = rotated(facing, up, rad * driftAngle);
            const float incline = elevation(facing);
            if (incline > 0) {
                arm.slopeBlend += .2f * ((player.grounded ? .1f : .6f) - arm.slopeBlend);
                facing = rotated(facing, normalized(cross(up, direction * sign)), rad * incline * arm.slopeBlend);
            }
            Vec desired = vertical * (lens.eyeHeight - lens.origin + airLift) - facing * lens.distance;
            if (i) {
                const float drop = 3 * std::min(0.f, 25 + incline);
                rearCorrection = rearCorrection + (player.up * drop - rearCorrection) * .3f;
                desired = desired + rearCorrection;
                if (player.rearView) target = target - rearCorrection;
            }
            const float y = player.grounded && player.speed > 30 && incline > 15 ? .1f : .03f;
            // Accumulate and renormalize in world space, preserving the rounding of each tick.
            Vec candidate = arm.eye + movement;
            const Vec change = player.position + desired - candidate;
            candidate = candidate + Vec{change[0] * .05f, change[1] * y, change[2] * .05f};
            arm.eye = player.position + armDirection(candidate - player.position) * lens.distance;
        }
        if (airborne > 20 && movement[1] < 0)
            fallPitch += .03f * (std::min(-.005f * movement[1], .3f) - fallPitch);
        else
            fallPitch += .2f * -fallPitch;
        previous = player.position;

        constexpr std::array<float, 6> boostZoom{.5f, .75f, 1, 1, .85f, .6f};
        if (!player.boosting)
            lensBoost = 0;
        else if (player.boostSlot < boostZoom.size())
            lensBoost = std::max(lensBoost, 12 * boostZoom[player.boostSlot]);
        fov += (lensBoost > 0 ? .1f : .03f) * (lens.fov + lensBoost - fov);
        return target;
    }
};
}  // namespace

struct Camera::State {
    Sequence sequence;
    Profile lens;
    float aspect;
    Route pan;
    Opening intro;
    Cursor cursor;
    Chase chase;
    float gridZoom{55};
    unsigned gridTime{};

    State(const Map& map, float aspect, const Archive* common, unsigned vehicle, const GridSlot& start)
        : sequence(map), aspect(aspect) {
        if (!(aspect > 0 && std::isfinite(aspect))) throw std::invalid_argument("Invalid camera aspect ratio");
        if (common) {
            lens = Profile(*common, vehicle, aspect > 1.5f);
            pan = readPan(common->at("race_camera.bcp"), start);
        }
        reset();
    }

    void reset() {
        intro = {};
        intro.index = sequence.first;
        cursor = {};
        chase = {};
        gridZoom = 55;
        gridTime = 0;
    }
};

Camera::Camera(Data kmp, float aspect) : state(std::make_unique<State>(Map(kmp), aspect, nullptr, 1, GridSlot{})) {}
Camera::Camera(Data kmp, const Archive& common, unsigned vehicle, float aspect, unsigned slot, unsigned count)
    : state(std::make_unique<State>(Map(kmp), aspect, &common, vehicle, grid(Map(kmp), slot, count))) {}
Camera::Camera(Data kmp, const Archive& common, unsigned vehicle, float aspect, const GridSlot& start)
    : state(std::make_unique<State>(Map(kmp), aspect, &common, vehicle, start)) {}
Camera::~Camera() = default;
Camera::Camera(Camera&&) noexcept = default;
Camera& Camera::operator=(Camera&&) noexcept = default;
void Camera::reset() { state->reset(); }
unsigned Camera::openingDuration() const { return state->sequence.duration; }
unsigned Camera::shotIndex() const { return state->intro.index; }

View inBetween(const View& first, const View& second, float fraction) {
    if (fraction <= 0) return first;
    if (fraction >= 1) return second;
    const Vec eye = first.eye + (second.eye - first.eye) * fraction;
    const Vec aim = first.target + (second.target - first.target) * fraction;
    return lookAt(eye, aim, std::lerp(first.fovY, second.fovY, fraction), first.aspect);
}

bool Camera::opening() const { return state->intro.index != 255; }

void Camera::beginGrid(const CameraPlayer& initialPlayer) {
    state->reset();
    state->intro.index = 255;
    state->chase.start(state->lens, initialPlayer);
    if (!state->pan.points.empty()) state->pan.points.back().position = state->chase.arms[0].eye;
}

View Camera::advance(const CameraPlayer& player, bool skip) {
    State& s = *state;
    if (opening() && !skip) return s.intro.advance(s.sequence, s.aspect);
    if (!s.chase.ready) beginGrid(player);
    const Vec target = s.chase.update(player, s.lens, s.gridTime);
    Vec eye = s.chase.arms[player.rearView].eye;
    float zoom = s.chase.fov;
    if (s.gridTime < 170 && !s.pan.points.empty()) {
        // The endpoint follows the preceding chase eye. Hold the last sample until the pan ends.
        if (!s.cursor.finished) s.cursor.sample(s.pan);
        s.pan.points.back().position = eye;
        eye = s.cursor.eye;
        s.gridZoom += .07f * (s.lens.fov - s.gridZoom);
        zoom = s.gridZoom;
    }
    ++s.gridTime;
    return lookAt(eye, target, zoom, s.aspect);
}
}  // namespace native::course
