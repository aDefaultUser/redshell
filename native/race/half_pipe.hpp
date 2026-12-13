#pragma once

#include "dynamics.hpp"

namespace native::course {

// The half-pipe (KCL type 19, the PlayerZipper object, 0x80574340). Leaving a type 19 floor
// starts a flight that keeps the kart's attitude to its velocity and holds it against the
// half-pipe walls (types 13, 28 and 31, and other walls when those are out of reach) until it
// lands, which gives the zipper boost. Tricks, which also run here, are not part of this.
class HalfPipe {
public:
    // What the zipper reads and moves on one move update, before dynamics.
    struct Kart {
        RigidBody& body;            // position, rotation, velocity, KartMove+0x44 as body.up
        Position3& smoothedUp;      // KartMove+0x38
        Position3& driveDirection;  // KartMove+0x5C
        float clearance;            // the BSP's first value
        float hopHeight;            // KartMove+0x22C
        unsigned airFrames;         // status +0x1C, already counted for this update
        // A KartAction (status +8 bit 0, such as an item hit) or +C bit 27 holds the zipper. The
        // port has neither yet.
        bool held{};
    };

    void reset() { *this = {}; }
    // A floor contact of the last collision pass touched type 19 (status +8 bit 9).
    void touchRamp() { ramp = true; }
    void clearRamp() { ramp = false; }
    bool touched() const { return ramp; }
    // Once per move update, first thing (0x80574340).
    void update(const CourseQuery&, Kart);
    bool flying() const { return flight; }  // status +8 bit 10
    // The flight's last wall probe placed the kart (status +8 bit 14), which skips the body query.
    bool holding() const { return flight && held; }
    // The last wall probe touched only type 28, so wheel contacts do not end the flight (+C bit 23).
    bool wallOnly() const { return onlyHalfPipeWall; }
    // 0x805758E4: ends a flight, returning whether one was active. The caller turns the drive
    // direction back to the body's forward and starts the zipper boost after more than five
    // updates in the air.
    bool end();

private:
    void probe(const CourseQuery&, Kart&, bool onRamp);
    bool ramp{}, rampBefore{}, flight{}, onlyHalfPipeWall{}, held{};
    int cooldown{};          // zipper +0x12
    Orientation attitude{};  // zipper +0x54: the takeoff rotation from local velocity to forward
    Position3 anchor{};      // zipper +0x64: where the last wall probe placed the kart
};

}  // namespace native::course
