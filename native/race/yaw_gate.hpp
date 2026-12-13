#pragma once

#include <algorithm>

#include "dynamics.hpp"
#include "physics_math.hpp"

namespace native::course {

// The gates at the end of the yaw rate update (0x8057C9BC..0x8057CB40 in 0x8057C69C), after the
// speed and stick terms and before a bike's wheelie factor. A KartAction or a half-pipe trick
// (status +8 bits 0 and 15) skips them all; the port has no half-pipe tricks.
struct YawGate {
    bool grounded{};      // status +4 bit 18
    bool rampWindow{};    // a boost ramp (+4 bit 31) whose flight opened the trick window (Trick+0x3A)
    bool steerablePad{};  // +8 bit 11: jump pad variant 4, until a contact pass without a jump pad
    unsigned airtime{};   // status +0x1C
    float degrees{};      // gateDegrees: the body's forward axis against the drive direction
};

// The angle gate reads the physical rotation (dynamics +0xF0, 0x8057CA70..0x8057CA84), not the drawn
// orientation (+0x100) that adds the stunt, lean and extra rotations.
inline float gateDegrees(const RigidBody& body, Position3 driveDirection) {
    return math::separationAngle(body.rotation.rotate({0, 0, 1}), driveDirection);
}

inline float gateYaw(float yaw, const YawGate& gate) {
    if (!gate.grounded) {
        if (gate.rampWindow) {
            yaw = 0;
        } else if (!gate.steerablePad && gate.airtime > 70) {
            yaw = 0;
        } else if (!gate.steerablePad && gate.airtime >= 30) {
            // The fade also drops any turn to the left (a negative rate) to none.
            yaw *= 1 - .025f * float(gate.airtime - 30);
            if (0 > yaw) yaw = 0;
        }
    }
    if (gate.degrees > 60) yaw *= std::max(0.f, 1 - (gate.degrees - 60) / (100.f - 60));
    return yaw;
}

}  // namespace native::course
