#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace native::course {

using Position3 = std::array<float, 3>;

// What a floor contact gains from moving water (KCL type 11, 0x8056E930). The variant of the
// deepest type 11 face in the query picks the flags: 1 gives 0xC20, 2 gives 0x100, 3 gives 0x8900
// and any other 0x20. Bits 0x800 (status +4 bit 22) and 0x8000 (status +0x10 bit 9 and the Star
// or Mega projection in 0x80597D4C) have no reader in the port yet and are not kept.
enum WaterFlag : std::uint8_t {
    wetWater = 1,       // 0x20 or 0x100: a wet floor
    additiveWater = 2,  // 0x100: the current adds up to the area's cap instead of easing in
    verticalWater = 4,  // 0x400: status +0xC bit 9, slower air decay and a vertical current
};

// The floor contacts of one update as 0x805980D8 sums them: the body first, then each active
// wheel, and only contacts with a floor. The moving road (0x80597A88, PlayerSub+0x40 to +0x50)
// and the water current (0x80597D4C) that follows it both read this one count.
struct FloorContacts {
    unsigned floors{};
    unsigned belts{};          // floors whose query kept a movement vector (ColInfo +0x3C)
    Position3 beltSum{};       // the sum of those vectors
    bool beltFloor{};          // KartCollide+0x2c bit 15: a floor contact also touched type 21
    unsigned wet{};            // floors on wet water
    std::uint8_t lastWater{};  // the WaterFlag bits of the most recent floor

    void add(bool touchedBelt, const std::optional<Position3>& movement, std::uint8_t water) {
        ++floors;
        beltFloor = beltFloor || touchedBelt;
        if (movement) {
            ++belts;
            for (unsigned i = 0; i < 3; ++i) beltSum[i] += (*movement)[i];
        }
        if (water & wetWater) ++wet;
        lastWater = water;
    }
};

}  // namespace native::course
