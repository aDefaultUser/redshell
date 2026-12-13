#pragma once

// Ordinary offline CPU driving decisions: trick and wheelie requests, the manual drift with its
// hop and mini-turbo release, the physical drift stick, the steering animation and the inputs of
// the heading step, checked against recorded CPU drift, steering, trick and wheelie decisions.
// Item strategy, avoidance, pursuit, ink and the other special turns are not part of this.
//
// One update runs the phases in the original order. The first three draw from the shared race
// stream and read the route state left by the previous update, so call them before the route
// advances. drive() reads only what they prepared.

#include <array>
#include <cstdint>

#include "rank_manager.hpp"

namespace native::race::cpu {

// AiParams_getAction: one kartAIActionParam row for the CPU mode and live place, each column
// truncated to a percent. 0 start boost, 1 burnout, 2 drift, 3 drift release, 4 trick, 5 wheelie.
using Actions = std::array<std::uint8_t, 8>;

// The route as the decisions see it, left by the previous update (0x8072A37C).
struct RouteView {
    bool switched{};                       // the previous update reached a point
    float corner{}, previousCorner{};      // corner angles of the current and previous points
    std::uint8_t drift{}, previousDrift{};  // ENPT +0x12 of the current and previous points
    std::uint16_t previousSetting{};       // ENPT +0x10 of the previous point (bike wheelies)
    float distance{};                      // from the kart to its target
};

// Kart status from the previous update (KartState +4, +8 and KartMove).
struct KartView {
    bool bike{};
    bool drifting{};    // +4 bit 3, a manual drift
    bool grounded{};    // +4 bit 18
    bool hopping{};     // +4 bit 19
    bool airStart{};    // +4 bit 23, the first airborne update
    bool jumpPad{};     // +4 bit 30
    bool damaged{};     // +8 bit 0
    bool driftSpeed{};  // above the drift threshold (0x8057EA94)
    float driftAngle{};  // KartMove+0x9C, the manual drift's outside angle in degrees
};

struct Command {
    bool accelerate{}, brake{}, drift{};
    float stick{};   // the AI stick before quantization (AIInfo+0x10)
    float visual{};  // the steering animation, clamped to [-1, 1] (AIInfo+0x14)
    // The heading step uses the drift rate and direction when the drift state was active at
    // the start of the update, so an entry or exit shows on the next update.
    bool driftHeading{};
    // Heading compensation for a changing drift angle, in radians about the smoothed up vector,
    // applied before the heading step (0x80731148). Zero when there is none.
    float turn{};
    std::uint8_t trick{};  // 0 none, 1 up, 2 down, 3 left, 4 right
};

// Stick quantization of the generated input (0x80732A70): seven steps per side toward zero.
float quantizeStick(float stick);

class Control {
public:
    // AITrickHandler::update and the bike variant (0x80735464, 0x80735724): on the first
    // airborne update off a jump that is not a jump pad, draw the trick chance and a direction.
    void requestTrick(const KartView&, const Actions&, bool mirror, Random&);
    // AITrickHandlerBike::calcWheelie (0x80735600), after a point change. ENPT setting 3 draws
    // a wheelie that later point changes keep requesting until a setting 4 point lowers it.
    // Karts have no wheelie handler.
    void requestWheelie(const RouteView&, const KartView&, const Actions&, bool advantage, Random&);
    // setBasicDriveInfo (0x8072A37C): the drift entry and release requests and the steering
    // animation's decay.
    void prepare(const RouteView&, const KartView&, const Actions&, Random&);
    // After the route advance: the drift state (0x80730BD8), the sticks (0x80730DB4,
    // 0x80730E9C) and the heading compensation (0x807314A0).
    Command drive(const KartView&);
    // A forced path reset at a respawn drops the wheelie latch. 0x8073269C calls the trick
    // handler slot that holds disableWheelie (inferred from the slot, not observed).
    void respawn() { wheelie = false; }

    // Enemy::DriveInfo requests, rebuilt every update (+0x18 and +0x24 to +0x27).
    struct Requests {
        bool drift{}, release{}, released{}, changed{};
        float side{};
    };
    // State for rendering and tests.
    const Requests& request() const { return requests; }
    bool drifting() const { return driftState; }
    float visualAngle() const { return visual; }

private:
    Requests requests{};
    float visual{};       // DriveInfo+0x1C before the display clamp
    bool latched{};       // the drift chance is drawn once per eligible stretch
    bool wheelie{};       // bike wheelie latch
    std::uint8_t trick{};  // this update's request
    bool driftState{};
    float direction{}, display{}, gain{}, wait{};
    float previousAngle{};  // AI+0xC, the last drift angle in radians
};

}  // namespace native::race::cpu
