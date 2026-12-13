#pragma once

// Rising and falling water that karts test their tires against (ObjectDirector +0x50): ObjPsea
// (GOBJ 2, 0x8082C234) and venice_nami (GOBJ 4, 0x8082E854). Each constructor registers itself
// there, so the last one a race creates is the one the karts see.

#include <cstdint>
#include <optional>

#include "object_clock.hpp"

namespace native::race {
struct CourseObject;
}

namespace native::course {

class SeaLevel {
public:
    static constexpr std::uint16_t pseaId = 2, namiId = 4;
    // The level object of a course route row, or none for any other object.
    static std::optional<SeaLevel> make(const race::CourseObject&);
    // The level (object +0x34) after the object update of this clock. ObjPsea counts its own
    // updates from the first one the scene runs, venice_nami follows the race timer.
    float level(const ObjectClock&) const;

private:
    enum class Kind : std::uint8_t { psea, nami };
    Kind kind{};
    // ObjPsea: the wave's center. venice_nami: the placement height its ramp starts from.
    float base{};
    // venice_nami's ramp (0x8082F148): a rise at rate to the first level, a hold that rises at
    // the second rate, the same again to the second level, and a final rise to the last.
    float rate{}, holdRate{}, first{}, second{}, last{};
    std::int32_t firstHold{}, secondHold{}, toFirst{}, toSecond{}, toLast{};
    float ramp(std::int32_t timer) const;
};

// What the sea check (0x8058677C, from 0x8057C3D4) makes of the lowest tire on one update.
struct SeaContact {
    bool wet{};    // status +8 bit 21
    bool falls{};  // more than 260 below the level: out of bounds at once
    // KartMove +0xB8 in place of the surface's, unless the kart resists it.
    std::optional<float> speedFactor;
};
// lowestTire is the lowest active tire bottom (WheelPhysics +0x60) the last wheel pass left,
// waterSpeed the vehicle's surface speed factor for KCL type 3 (KartStats +0x7C). A kart with
// off-road immunity, a Mega, a Bullet or a Thunder Cloud resists the slowdown.
SeaContact seaContact(float level, float lowestTire, bool resistant, float waterSpeed);

}  // namespace native::course
