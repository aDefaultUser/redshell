#include "cpu_control.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "trick.hpp"

namespace native::race::cpu {
namespace {

constexpr float epsilon = std::numeric_limits<float>::epsilon();

// 0x8073EFA8, 0x8073F064, 0x8073F108 and 0x8073F190 compare a draw below 100 with one column.
bool chance(Random& random, const Actions& actions, unsigned column) { return random.below(100) < actions[column]; }

// ENPT +0x12: 1 and 2 forbid a drift, 3 forces one at any angle. A release request skips the
// draw after a 2 point and never comes after a 3 point (0x8073B8E4, 0x8073B988).
bool sharpCorner(float corner) { return std::abs(corner) >= .3f; }

bool releaseRequested(const RouteView& route) {
    if (route.previousDrift == 3) return false;
    if (!sharpCorner(route.corner) || route.previousCorner * route.corner < 0) return true;
    return route.previousDrift == 1 || route.previousDrift == 2;
}

}  // namespace

float quantizeStick(float stick) { return static_cast<float>(static_cast<int>(7 * stick)) / 7; }

void Control::requestTrick(const KartView& kart, const Actions& actions, bool mirror, Random& random) {
    trick = 0;
    if (!kart.airStart || kart.jumpPad || kart.damaged || !chance(random, actions, 4)) return;
    // Karts pick up or down, bikes any of the four directions.
    const auto direction = static_cast<std::uint8_t>(random.below(kart.bike ? 4 : 2) + 1);
    trick = course::Trick::mirrored(direction, mirror);
}

void Control::requestWheelie(const RouteView& route, const KartView& kart, const Actions& actions, bool advantage,
                             Random& random) {
    if (!kart.bike || !route.switched) return;
    // The draw happens even while the rank manager's speed advantage blocks the latch.
    if (route.previousSetting == 3 && chance(random, actions, 5) && !advantage) wheelie = true;
    if (route.previousSetting == 4) {
        wheelie = false;
        trick = 2;
    }
    if (wheelie) trick = 1;
}

void Control::prepare(const RouteView& route, const KartView& kart, const Actions& actions, Random& random) {
    requests = {};
    // A point may start a drift outside the drift state at a sharp enough corner, close to the
    // target and above the drift speed. The chance is drawn once per eligible stretch.
    const bool eligible = !driftState && route.drift != 1 && route.drift != 2 &&
                          (sharpCorner(route.corner) || route.drift == 3) && kart.driftSpeed &&
                          route.distance < 5000;
    if (!eligible) {
        latched = false;
    } else if (!latched) {
        latched = true;
        if (chance(random, actions, 2)) {
            requests.drift = true;
            requests.side = route.corner <= 0 ? 1.f : -1.f;
        }
    }
    if (route.switched) {
        requests.changed = true;
        visual = 1.5f * route.previousCorner;
        if (releaseRequested(route)) {
            requests.release = true;
            // The probability object's enable byte (+0x15) held in every observed draw.
            requests.released = route.previousDrift != 2 && chance(random, actions, 3);
        }
    }
    visual += .01f * (0 - visual);
}

Command Control::drive(const KartView& kart) {
    Command command;
    command.driftHeading = driftState;
    command.trick = trick;
    trick = 0;
    if (!driftState) {
        command.visual = std::clamp(visual, -1.f, 1.f);
        command.accelerate = true;
        if (requests.drift) {
            // The display counter carries over from the last drift.
            direction = requests.side;
            gain = wait = 0;
            driftState = true;
        }
    } else {
        // Steer by the drift side, easing in on the ground and reversed through the hop.
        const float stick = !kart.grounded || kart.hopping ? -direction : direction * gain;
        command.stick = stick;
        if (requests.changed) display = 0;
        command.visual = display < 8 ? 0 : display < 38 ? stick : display < 48 ? 0 : stick;
        gain = std::min(gain + .05f, 1.f);
        display = std::min(display + 1, 9999.9f);
        command.accelerate = command.drift = true;
        if (!kart.drifting && !kart.hopping) {
            // Twelve updates without a drift or hop give up the drift state.
            if (wait <= 10)
                wait += 1;
            else
                driftState = false;
        } else {
            if (requests.release) {
                // A failed release brakes instead, which ends the drift without a mini-turbo.
                if (!requests.released) {
                    command.accelerate = command.drift = false;
                    command.brake = true;
                }
                driftState = false;
            }
            wait = 0;
        }
    }
    // 0x807314A0 turns against a change in the manual drift angle.
    const float angle = .0174532924f * kart.driftAngle;
    const float delta = angle - previousAngle;
    if (std::abs(delta) > epsilon && kart.drifting) command.turn = -std::clamp(delta, -.08f, .08f) * .5f;
    previousAngle = angle;
    return command;
}

}  // namespace native::race::cpu
