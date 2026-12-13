#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace native::course {

using Position3 = std::array<float, 3>;

// A conveyor belt object from the KMP. Belts own no collision: the course's type 21 faces carry a
// variant, and ObjBelt::processCollision (0x807FC294) asks the object serving that variant for the
// velocity of the deepest type 21 face a query touched. BeltEasy (602) serves variants 2 and 3,
// BeltCrossing (603) variants 0 and 1 and BeltCurveA (604) variants 4 and 5. BeltCurveB (605) has no
// object class; its name is only one of CurveA's models.
struct BeltObject {
    std::uint16_t id{};
    Position3 position{};
    std::array<std::uint16_t, 8> settings{};
};

class Belts {
public:
    static bool isBelt(std::uint16_t objectId) { return objectId >= 602 && objectId <= 604; }
    explicit Belts(std::span<const BeltObject> objects = {});
    // The velocity a type 21 face of this variant gives a query centered at `at` on the race
    // manager's counter (RaceManager+0x20), or nothing when no object serves the variant.
    std::optional<Position3> velocity(unsigned variant, Position3 at, std::int32_t counter) const;

private:
    // ObjBeltCurveA: the direction reverses after the first time and returns after the second,
    // both in updates (settings 2 and 3 times 60). The speed eases over 60 updates around each.
    struct Curve {
        Position3 position;
        bool reversed;  // setting 1 is 1
        std::int32_t first, second;
        std::array<float, 4> rotation;  // makeR(0, pi/2, 0): row 0 x and z, row 2 x and z
    };
    bool easy{}, crossing{};
    std::vector<Curve> curves;  // KMP order; the first one wins a tie
};

// PlayerSub+0x40 to +0x50, summed by 0x805980D8 for the body and each wheel with a floor contact.
struct BeltContacts {
    unsigned floors{}, belts{};
    Position3 sum{};
    bool beltFloor{};  // KartCollide+0x2c bit 15: a floor contact also touched type 21
    void add(bool touchedBelt, const std::optional<Position3>& velocity);
};

// What PlayerSub_updateMovingRoad reads from the kart besides the contacts.
struct MovingRoadState {
    Position3 direction{};  // KartMove+0x68
    unsigned airFrames{};   // status +0x1C
    bool cpu{};
    // Status +8 bit 26 (set by 0x80745164) or +0xC bit 27 (Bullet Bill): the belt is ignored.
    bool detached{};
    // Status +8 bit 31 (Star), +0xC bits 15 (Mega) and 29 (Thunder Cloud): the belt can only push
    // along the drive direction.
    bool powered{};
    float cpuBackward{1};  // PlayerSub+0x5C, 1 from construction (0x80596328)
};

// PlayerSub_updateMovingRoad (0x80597A88). Off a belt the eased velocity (KartPhysics+0x84) decays
// by 0.7 on the ground, by 1 for the first 20 updates in the air and by 0.9 after. On a belt the
// velocity sum over all floor contacts sets a target, which may be projected onto the drive
// direction, and the eased velocity moves 0.2 of the way toward it. Returns the new dynamics +0xB0.
Position3 updateMovingRoad(Position3& eased, const BeltContacts&, const MovingRoadState&);

}  // namespace native::course
