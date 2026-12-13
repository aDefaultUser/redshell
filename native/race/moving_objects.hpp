#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "object_clock.hpp"

namespace native::course {

using Position3 = std::array<float, 3>;

// Where a moving object stands on one update. Its collision file stays in its own frame
// (Field::ObjColManager): EGG makeRT of radians and position, without scale, and a uniform
// collision scale.
struct ObjectPose {
    Position3 position{}, radians{};
    float scale{1};
    Position3 size{1, 1, 1};  // the model's scale
    bool removed{};           // the object has left the course: no collision and no model
};

// A route object that moves or resizes its own collision file on the race timer
// (RaceManager+0x20). 606 escalator (ObjEscalator, 0x807FFB20) is one flight of steps that
// scrolls along its slope. 608 escalator_group (0x8080178C) places two of them side by side, the
// second running the other way. 203 WLwallGC (0x8086BC1C) slides back and forth along its local
// -Z. 509 FlamePole (0x8067E6F4) grows from its base and shrinks back on a cycle. 504 and 505
// bulldozer_left and bulldozer_right (ObjBulldozer, 0x807FD938) push out along X and back.
// 518 casino_roulette (0x8086AC20) turns about Y. 529 RM_ring1 (0x80811E48) drops away after its
// delay, shake and wait, on its own count of object updates.
class MovingObject {
public:
    enum class Kind { escalator, wall, flamePole, bulldozer, roulette, ring };

    static bool covers(std::uint16_t objectId);
    // The objects one placement creates: two for an escalator group, none for a flame pole
    // without a maximum scale (its placement-dependent fallback is not ported), one otherwise.
    static std::vector<MovingObject> make(std::uint16_t objectId, Position3 position, Position3 rotationDegrees,
                                          Position3 scale, const std::array<std::uint16_t, 8>& settings);
    // The lower-case collision file of an object ID and first setting, and the model it draws when
    // that is not its class name.
    static std::string collisionFile(std::uint16_t objectId, std::int16_t firstSetting);
    static std::string modelFile(std::uint16_t objectId);

    Kind kind() const { return type; }
    // The pose after this clock's object update. A ring counts object updates; the others the
    // race timer.
    ObjectPose pose(const ObjectClock&) const;
    ObjectPose pose(std::int32_t raceTimer) const;
    // The pose drawn between two updates. A step flight blends its scroll the short way round.
    ObjectPose between(const ObjectClock& clock, const ObjectClock& next, float fraction) const;
    // Whether a query centered here reaches the collision: an escalator tests only centers strictly
    // between 87.5 and 1750 above its placement (0x808011CC). Other objects take every query.
    bool reaches(Position3 center) const;
    // The velocity an escalator gives the deepest type 21 face of a query it touched.
    std::optional<Position3> surfaceVelocity(std::int32_t raceTimer) const;
    // What the object's update hands its collision as the movement vector (vtable +0x128 into
    // ObjColManager +0x68): an escalator's surface velocity, and for walls, bulldozers and rings
    // the change of position over this update. The roulette and the flame pole set none.
    Position3 movement(const ObjectClock&) const;
    // The roulette's own movement vector for a query centered here (0x8086B720): the center's XZ
    // turned by one update's rotation, put back at its own radius, less the center.
    Position3 turnMovement(Position3 center) const;

private:
    Kind type{};
    Position3 base{}, radians{}, size{1, 1, 1};
    float scale{1};
    // Escalator: the direction of one unit of scroll, R (0, 10, -30), the speeds before, between
    // and after the two changes, the change times and the height gate.
    Position3 slope{};
    std::array<float, 3> speeds{};
    std::array<std::int32_t, 2> changes{};
    float low{}, high{};
    // Wall: the far end, the start delay, the end of each hold and travel, and the travel time.
    // A wall with no speed stays at its placement.
    Position3 end{};
    std::uint32_t delay{}, travel{}, cycle{};
    std::array<std::uint32_t, 3> marks{};
    bool still{};
    // Flame pole: the start delay, the extra hold, the largest scale and the growth per update.
    std::int32_t poleDelay{}, poleHold{};
    float largest{1}, growth{};
    // Bulldozer: the phase offset, travel time, hold, cycle and half cycle, the range and angle per
    // update, and whether the offset adds to X (the left machine).
    std::int32_t start{}, push{2}, hold{}, period{}, half{};
    float range{}, angleStep{};
    bool left{};
    // Ring: whether it ever starts, and its start delay, shake and wait in updates.
    bool ringTimed{};
    std::int32_t ringDelay{}, ringShake{}, ringWait{};

    float speed(std::int32_t raceTimer) const;
    float scroll(std::int32_t raceTimer) const;
    Position3 slide(std::int32_t raceTimer) const;
    float flameScale(std::int32_t raceTimer) const;
    float bulldozerOffset(std::int32_t raceTimer) const;
    ObjectPose ringPose(std::uint32_t updates) const;
};

}  // namespace native::course
