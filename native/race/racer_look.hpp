#pragma once

// The item look of a drawn kart (RacerStatusView). The rider motion, the suspension and the IK
// solve the kart at its true size and attitude, then one transform reshapes the solved geometry.

#include <array>
#include <cmath>
#include <optional>
#include <vector>

#include "back_motion.hpp"
#include "item_effects.hpp"
#include "skeletal_animation.hpp"
#include "suspension.hpp"

namespace native::race {

// An invertible affine transform's inverse.
inline skeletal::Matrix inverseAffine(const skeletal::Matrix& m) {
    const auto t = skeletal::normalTransform(m, false);  // the inverse, transposed
    skeletal::Matrix r{t[0], t[3], t[6], 0, t[1], t[4], t[7], 0, t[2], t[5], t[8], 0};
    for (unsigned row = 0; row < 12; row += 4) r[row + 3] = -(r[row] * m[3] + r[row + 1] * m[7] + r[row + 2] * m[11]);
    return r;
}

// The look as one eye-space transform: a crush's flattening, the damage turn about the up then the
// right axis and the mega or shrunk size, in chassis axes about the chassis origin. Empty when the
// kart is drawn as it is.
inline std::optional<skeletal::Matrix> itemLook(const skeletal::Matrix& view, const course::Transform3& chassis,
                                                const RacerStatusView& look) {
    if (look.scale == 1 && look.pressY == 1 && look.spin == 0 && look.flip == 0) return {};
    const Vec3 origin{chassis[3], chassis[7], chassis[11]};
    const Vec3 right{chassis[0], chassis[4], chassis[8]}, up{chassis[1], chassis[5], chassis[9]};
    const auto turn = [](Vec3 v, Vec3 axis, float degrees) {
        const float a = degrees * 0.0174532924f, c = std::cos(a), s = std::sin(a);
        return v * c + cross(axis, v) * s + axis * (dot(axis, v) * (1 - c));
    };
    const auto place = [&](Vec3 v) {
        v = v + up * (dot(v, up) * (look.pressY - 1));
        return turn(turn(v, up, look.spin), right, look.flip) * look.scale;
    };
    const Vec3 x = place({1, 0, 0}), y = place({0, 1, 0}), z = place({0, 0, 1}), o = origin - place(origin);
    const skeletal::Matrix world{x.x, y.x, z.x, o.x, x.y, y.y, z.y, o.y, x.z, y.z, z.z, o.z};
    return skeletal::concat(skeletal::concat(view, world), inverseAffine(view));
}

// A press flattens the drawn kart but not its hubs, which stay on the suspension's own contacts.
// Lift each hub away from the chassis by the inverse press so that the flattening returns it.
inline void holdHubs(std::array<course::WheelState, 4>& wheels, const course::Transform3& chassis, float pressY) {
    if (pressY == 1 || !(pressY > 0)) return;
    const Vec3 origin{chassis[3], chassis[7], chassis[11]}, up{chassis[1], chassis[5], chassis[9]};
    for (auto& wheel : wheels) {
        const Vec3 c{wheel.center[0], wheel.center[1], wheel.center[2]};
        const Vec3 held = c + up * (dot(c - origin, up) * (1 / pressY - 1));
        wheel.center = {held.x, held.y, held.z};
    }
}

// Reshape posed eye-space transforms, normal matrices included.
inline void reshape(std::vector<back::Transform>& pose, const skeletal::Matrix& look) {
    const auto normal = skeletal::normalTransform(look, false);
    for (auto& m : pose) {
        m.position = skeletal::concat(look, m.position);
        std::array<float, 9> n{};
        for (unsigned r = 0; r < 9; r += 3)
            for (unsigned c = 0; c < 3; ++c)
                n[r + c] = normal[r] * m.normal[c] + normal[r + 1] * m.normal[3 + c] + normal[r + 2] * m.normal[6 + c];
        m.normal = n;
    }
}

}  // namespace native::race
