// The item look reshapes a solved kart pose: identity, size, press, turns, normals, shadow and LOD
// poses, held hubs and repeatability. With the extracted disc's files directory it also checks that
// a look leaves no trace in the rider motion.
#include <cstdio>
#include <cstdlib>

#include "archive.hpp"
#include "racer_look.hpp"
#include "rider_motion.hpp"

using namespace native;
using namespace native::race;
using Matrix = skeletal::Matrix;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

bool near(float a, float b, float tolerance = 1e-3f) { return std::fabs(a - b) <= tolerance * (1 + std::fabs(b)); }
bool near(Vec3 a, Vec3 b, float tolerance = 1e-3f) {
    return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.z, b.z, tolerance);
}

Vec3 point(const Matrix& m, Vec3 p) {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
            m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}
Vec3 direction(const Matrix& m, Vec3 d) {
    return {m[0] * d.x + m[1] * d.y + m[2] * d.z, m[4] * d.x + m[5] * d.y + m[6] * d.z, m[8] * d.x + m[9] * d.y + m[10] * d.z};
}
Vec3 normal(const std::array<float, 9>& n, Vec3 d) {
    return {n[0] * d.x + n[1] * d.y + n[2] * d.z, n[3] * d.x + n[4] * d.y + n[5] * d.z, n[6] * d.x + n[7] * d.y + n[8] * d.z};
}

// A rigid transform: rotation by yaw then pitch, then a translation.
Matrix rigid(float yaw, float pitch, Vec3 at) {
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    return {cy, sy * sp, sy * cp, at.x, 0, cp, -sp, at.y, -sy, cy * sp, cy * cp, at.z};
}

const Matrix view = rigid(.7f, -.2f, {120, -340, -2500});
const course::Transform3 chassis = rigid(-1.1f, .15f, {-3300, 820, 14100});
const Vec3 origin{chassis[3], chassis[7], chassis[11]};
const Vec3 right{chassis[0], chassis[4], chassis[8]}, up{chassis[1], chassis[5], chassis[9]},
    forward{chassis[2], chassis[6], chassis[10]};

// A world point at chassis coordinates.
Vec3 local(float x, float y, float z) { return origin + right * x + up * y + forward * z; }

RacerStatusView status(float scale, float press, float spin = 0, float flip = 0) {
    RacerStatusView look;
    look.scale = scale;
    look.pressY = press;
    look.spin = spin;
    look.flip = flip;
    return look;
}

// The eye-space image of a world point under a look.
Vec3 shown(const Matrix& look, Vec3 world) { return point(look, point(view, world)); }

void identity() {
    check(!itemLook(view, chassis, RacerStatusView{}), "neutral look");
    RacerStatusView bullet;
    bullet.bullet = bullet.star = bullet.ink = bullet.cloud = true;
    check(!itemLook(view, chassis, bullet), "statuses without a shape");
    std::array<course::WheelState, 4> wheels{};
    for (unsigned i = 0; i < 4; ++i) wheels[i].center = {float(i), 2.f * float(i), -float(i)};
    const auto before = wheels;
    holdHubs(wheels, chassis, 1);
    bool same = true;
    for (unsigned i = 0; i < 4; ++i) same = same && wheels[i].center == before[i].center;
    check(same, "hubs without a press");
}

void scaled() {
    const auto look = *itemLook(view, chassis, status(2, 1));
    check(near(shown(look, origin), point(view, origin)), "size keeps the chassis origin");
    const Vec3 p = local(40, 75, -110);
    check(near(shown(look, p), point(view, origin + (p - origin) * 2)), "size about the chassis origin");
    const auto small = *itemLook(view, chassis, status(.7f, 1));
    check(near(shown(small, p), point(view, origin + (p - origin) * .7f)), "shrunk size");
}

void pressed() {
    const auto look = *itemLook(view, chassis, status(1, .3f));
    check(near(shown(look, local(55, 80, -30)), point(view, local(55, 24, -30))), "press flattens along the chassis up");
    check(near(shown(look, local(90, 0, 60)), point(view, local(90, 0, 60))), "press keeps the chassis plane");
    // Together with mega size the press stays in chassis axes.
    const auto both = *itemLook(view, chassis, status(2, .5f));
    check(near(shown(both, local(10, 40, 20)), point(view, origin + (local(10, 20, 20) - origin) * 2)), "press and size");
}

void turned() {
    const auto spin = *itemLook(view, chassis, status(1, 1, 90));
    check(near(shown(spin, origin + forward * 100), point(view, origin + cross(up, forward) * 100)), "spin about up");
    const auto flip = *itemLook(view, chassis, status(1, 1, 0, 90));
    check(near(shown(flip, origin + up * 100), point(view, origin + cross(right, up) * 100)), "flip about right");
    // Whole turns come back to the kart's own attitude.
    const auto whole = *itemLook(view, chassis, status(1, 1, 360, 720));
    const Vec3 p = local(-60, 45, 130);
    check(near(shown(whole, p), point(view, p), 1e-4f), "whole turns");
}

// The transformed normal stays perpendicular to the transformed surface.
void normals() {
    const auto look = *itemLook(view, chassis, status(1.6f, .3f, 35, 20));
    const Matrix part = skeletal::concat(view, rigid(.4f, .9f, {30, 60, -20}));
    const Vec3 n = normalized(Vec3{1, 2, 3}), t1 = normalized(cross(n, Vec3{0, 0, 1})), t2 = cross(n, t1);
    for (const bool uniform : {true, false}) {
        std::vector<back::Transform> pose{{part, skeletal::normalTransform(part, uniform)}};
        reshape(pose, look);
        const Vec3 shownNormal = normalized(normal(pose[0].normal, n));
        check(near(dot(shownNormal, normalized(direction(pose[0].position, t1))), 0, 1e-4f) &&
                  near(dot(shownNormal, normalized(direction(pose[0].position, t2))), 0, 1e-4f),
              uniform ? "uniform (LOD) normals" : "general normals");
        check(dot(shownNormal, normalized(direction(skeletal::concat(look, part), n))) > 0, "normals keep their side");
    }
    // A collapsed accessory stays collapsed.
    std::vector<back::Transform> hidden{{Matrix{}, {}}};
    reshape(hidden, look);
    bool collapsed = hidden[0].normal == std::array<float, 9>{};
    for (unsigned k = 0; k < 12; ++k) collapsed = collapsed && (k % 4 == 3 || hidden[0].position[k] == 0);
    check(collapsed, "collapsed part");
}

// The kart shadow volume (vertically squashed) and the LOD (rigid, uniform normals) take the same
// transform as the full model.
void shadowAndLod() {
    const auto look = *itemLook(view, chassis, status(2, .3f, 50));
    const Matrix squash{1, 0, 0, 0, 0, .8f, 0, 0, 0, 0, 1, 0};
    const Matrix shadow = skeletal::concat(skeletal::concat(view, chassis), squash);
    const Matrix lod = skeletal::concat(view, chassis);
    std::vector<back::Transform> shadows{{shadow, skeletal::normalTransform(shadow, false)}};
    std::vector<back::Transform> lods{{lod, skeletal::normalTransform(lod, true)}};
    reshape(shadows, look);
    reshape(lods, look);
    const Vec3 corner{70, -20, 110};
    check(near(point(shadows[0].position, corner), point(look, point(shadow, corner))), "shadow position");
    check(near(point(lods[0].position, corner), point(look, point(lod, corner))), "LOD position");
    const auto expected = skeletal::normalTransform(skeletal::concat(look, lod), false);
    const Vec3 a = normalized(normal(lods[0].normal, {0, 1, 0})), b = normalized(normal(expected, {0, 1, 0}));
    check(near(a, b, 1e-4f), "flattened LOD normal");
}

// A pressed kart's hubs stay where the suspension put them: holding them before the motion and
// flattening the solved kart after it returns them.
void heldHubs() {
    const float press = .3f;
    std::array<course::WheelState, 4> wheels{};
    const Vec3 hubs[4]{local(-60, -25, 80), local(60, -25, 80), local(-62, -30, -75), local(62, -30, -75)};
    for (unsigned i = 0; i < 4; ++i) {
        wheels[i].center = {hubs[i].x, hubs[i].y, hubs[i].z};
        wheels[i].tireRadius = 21;
    }
    holdHubs(wheels, chassis, press);
    const auto look = *itemLook(view, chassis, status(1.4f, press, 30));
    const auto spinOnly = *itemLook(view, chassis, status(1.4f, 1, 30));
    bool back = true, radius = true;
    for (unsigned i = 0; i < 4; ++i) {
        const Vec3 held{wheels[i].center[0], wheels[i].center[1], wheels[i].center[2]};
        back = back && near(shown(look, held), shown(spinOnly, hubs[i]));
        radius = radius && wheels[i].tireRadius == 21;
    }
    check(back, "held hubs return to their contacts");
    check(radius, "tire radius untouched");
}

// The same look gives the same matrices every time, and reshaping a copy leaves the source alone.
void repeatable() {
    const auto look = status(1.9f, .55f, 123, 45);
    const auto a = *itemLook(view, chassis, look), b = *itemLook(view, chassis, look);
    check(a == b, "repeat look");
    const Matrix part = skeletal::concat(view, chassis);
    const std::vector<back::Transform> source{{part, skeletal::normalTransform(part, true)}};
    auto first = source, second = source;
    reshape(first, a);
    reshape(second, b);
    check(first[0].position == second[0].position && first[0].normal == second[0].normal, "repeat reshape");
    check(source[0].position == part, "source pose kept");
    // Undoing the look restores the pose.
    reshape(first, inverseAffine(a));
    bool restored = true;
    for (unsigned k = 0; k < 12; ++k) restored = restored && near(first[0].position[k], part[k], 1e-4f);
    check(restored, "inverse restores the pose");
}

// A press and mega episode leaves every solved matrix of the rider motion as if it never happened.
void motionRestores(const std::filesystem::path& files) {
    const auto common = loadArchive(files / "Race/Common.szs");
    for (const auto [driver, vehicle] : {std::pair{0u, 1u}, {0u, 19u}}) {
        const auto racer = rider::loadRacer(files, driver, vehicle);
        rider::Motion plain(racer, common), looked(racer, common);
        course::View camera{};
        camera.view = {1, 0, 0, 0, 0, 1, 0, -150, 0, 0, 1, -600};
        bool same = true;
        for (unsigned tick = 0; tick < 300; ++tick) {
            const float z = 50.f * float(tick);
            const course::Transform3 pose{1, 0, 0, 0, 0, 1, 0, 30, 0, 0, 1, z};
            course::DriverState state;
            state.position = {0, 30, z};
            state.velocity = {0, 0, 50};
            state.speed = 50;
            state.speedRatio = .6f;
            const course::DriverInput input{true, tick % 90 < 45 ? .4f : -.3f, true, false, false, tick % 120 > 80};
            std::array<course::WheelState, 4> wheels{};
            const float hubs[4][3]{{-55, -12, 60}, {55, -12, 60}, {-58, -14, -65}, {58, -14, -65}};
            for (unsigned w = 0; w < 4; ++w) {
                wheels[w].center = {hubs[w][0], 30 + hubs[w][1] - 3.f * float(tick % 7), z + hubs[w][2]};
                wheels[w].tireRadius = 20 + float(tick % 5);
            }
            auto held = wheels;
            if (tick >= 100 && tick < 200) holdHubs(held, pose, .3f);
            const auto a = plain.advance(state, input, camera, &pose, &wheels);
            const auto b = looked.advance(state, input, camera, &pose, &held);
            if (tick >= 100 && tick < 200) continue;
            same = same && a.parts.size() == b.parts.size() && a.eyeTexture == b.eyeTexture;
            for (unsigned p = 0; same && p < a.parts.size(); ++p) {
                const auto &m = a.parts[p].pose.matrices, &n = b.parts[p].pose.matrices;
                same = m.size() == n.size();
                for (unsigned k = 0; same && k < m.size(); ++k) same = m[k].position == n[k].position && m[k].normal == n[k].normal;
            }
        }
        check(same, vehicle < 18 ? "kart motion after a look" : "bike motion after a look");
    }
}

}  // namespace

int main(int argc, char** argv) {
    identity();
    scaled();
    pressed();
    turned();
    normals();
    shadowAndLod();
    heldHubs();
    repeatable();
    if (argc > 1) motionRestores(argv[1]);
    if (failures) return EXIT_FAILURE;
    std::printf("racer look checks passed\n");
}
