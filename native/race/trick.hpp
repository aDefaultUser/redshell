#pragma once

#include <cstdint>
#include <optional>

#include "dynamics.hpp"

namespace native::course {

// Trick input, takeoff, spin and landing for one racer (PlayerTrick 0x80575A44 and the bike
// variant 0x80576758). Directions follow the controller's trick field (input +0x3A): 1 up,
// 2 down, 3 left and 4 right. Modes follow the boost ramp variant: 0 stunt, 1 flip, 2 double.
class Trick {
public:
    // The racer state the trick reads before the direction update. Air time and the ramp type
    // (status +0x74, -1 off a ramp) come from the last contact pass.
    struct Air {
        unsigned airtime{};
        int rampType{-1};
        bool grounded{};     // status +4 bit 18
        bool rampBoost{};    // status +4 bit 31, the boost ramp timer
        bool rampContact{};  // collision +0x2C bit 4, the last contact pass touched a boost ramp
        bool damaged{};      // status +8 bit 0, a KartAction
    };
    struct Landing {
        unsigned boost{};                   // slot 4 duration, 0 without a trick
        std::optional<Orientation> settle;  // the last spin, to decay from the body
    };

    explicit Trick(bool bike = false) : bike(bike) {}

    // Mirror mode swaps left and right for every source, player, ghost or CPU (0x8051EB68).
    static constexpr std::uint8_t mirrored(std::uint8_t direction, bool mirror) {
        return mirror && (direction == 3 || direction == 4) ? std::uint8_t(7 - direction) : direction;
    }

    // The contact pass (0x80594BD4): track trickable ground and end a trick on the first
    // contact once its minimum air time has passed.
    Landing contact(bool grounded, bool trickableGround);
    // 0x805763E4, before the direction update. Returns this update's spin, if any.
    std::optional<Orientation> update(std::uint8_t direction, const Air&);
    // 0x8057A140 skips the steering and ground projection during a trick and in a flight that
    // opened its trick window on a boost ramp.
    bool holdsDirection(const Air& air) const { return active || (rampWindow && air.rampBoost && !air.grounded); }
    // 0x80575D7C, after the direction update. True if a trick started.
    bool tryStart(float cappedSpeedRatio, int rampType);
    // 0x805766B8 from an accepted KartAction: a trick ends without its landing boost. Returns the
    // spin to decay from the body, if one was turning.
    std::optional<Orientation> end();
    // 0x80576230: lift the drive direction about the smoothed up and drive cross product.
    // Empty for an elevation above the mode's cap. The caller skips this on a jump pad.
    static std::optional<Position3> lift(Position3 drive, Position3 projected, Position3 smoothedUp,
                                         unsigned weightClass, unsigned mode);

    // State for rendering, sound and tests. The request (status +8 bit 5) never outlives an update.
    bool started() const { return active; }
    unsigned trickMode() const { return mode; }
    std::uint8_t trickDirection() const { return direction; }
    bool trickable() const { return trickableFlag; }
    // Trick+0x3A: this flight opened its trick window on a boost ramp. Ground other than a ramp closes it.
    bool rampWindowOpen() const { return rampWindow; }
    std::int16_t buffered() const { return buffer; }
    std::int16_t minimumAirtime() const { return airLeft; }
    // Status +0xA6: positive for three updates after trickable ground, also through the air.
    std::int16_t trickableTimer() const { return trickableTicks; }

    // Rotation parameters at 0x80891800: initial speed, floor, minimum coefficient and step.
    struct Spin {
        float speed, floor, minimum, step;
    };
    struct Rotation {
        float angle{}, speed{}, coefficient{1}, maximum{};
        const Spin* spin{};
        unsigned category{};
        float sign{1};
    };
    const Rotation& rotationState() const { return rotation; }
    Orientation spinRotation() const { return spinQuat; }

private:
    bool bike;
    std::uint8_t direction{};
    std::int16_t buffer{}, airLeft{}, trickableTicks{};
    bool request{}, active{}, rotating{}, rampWindow{}, trickableFlag{};
    unsigned mode{};
    Rotation rotation{};
    Orientation spinQuat{};

    void setup();
    void rotate();
};

}  // namespace native::course
