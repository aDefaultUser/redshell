#pragma once

#include <array>
#include <optional>

#include "object_model.hpp"
#include "types.hpp"

namespace native::race {

// The starting official who lowers the countdown lamps in front of the
// player's kart during the countdown and rises away after the start. Logic
// only: the object renderer draws the models from these states.
//
// Ages count updates from the first motion, which runs on grid tick 1. The
// state drawn for grid tick g is the one the update at age g - 1 produced.
namespace signal {

// Update ages of the countdown, from the start at the GO update.
constexpr unsigned goAge = 410;
constexpr unsigned descentTicks = 120, ascentTicks = 60;
constexpr unsigned holdAfterGo = 11;           // Updates at the bottom after GO.
constexpr unsigned ascentStart = goAge + holdAfterGo + 1;
constexpr unsigned spinExit = ascentStart + 20;  // The horizontal spin out begins.
// The first lamp, the next two and the start lamp, 60 updates apart.
constexpr std::array<unsigned, 4> lampAges{goAge - 180, goAge - 120, goAge - 60, goAge};
// Body and rod clips: the wave loop, then the countdown clip with a blend.
constexpr unsigned waveLength = 119, countdownAge = 181;
constexpr float blendRate = .05f;

struct Clips {
    float waveFrame{};       // Frame of the wave loop, held once the countdown clip starts.
    float countdownFrame{};  // Frame of the countdown clip.
    float countdownWeight{}; // Blend weight of the countdown clip over the held wave pose.
    unsigned lamp{};         // Lamp clip: light 1, 2, 3 or start.
    float lampFrame{};       // Before the first change, light 1 rests at frame 0.
};

// Animation state shown at a grid tick. Fractions blend toward the next tick.
Clips clips(float gridTick);

struct Pose {
    unsigned gridTick{};
    bool visible{};
    object::Matrix world{};  // Body model matrix, also the base of the attached parts.
};

// What the motion reads from the player's kart after its update.
struct Kart {
    Vec3 position, direction, forward;  // Drive direction and the chassis forward axis.
};

class Motion {
public:
    // Call once per logical tick with its grid tick. Grid tick 0 and earlier
    // ticks restart the actor. Repeated ticks are ignored.
    void update(unsigned gridTick, const Kart& kart);
    // The stored state of a recent tick.
    std::optional<Pose> at(unsigned gridTick) const;

    // Internal follower state, exposed for comparisons with recordings.
    struct State {
        Vec3 position, velocity, forward{0, 0, 1}, facing{0, 0, 1}, previousKart, tilt, local, target;
        float turnWeight{}, followWeight{1};
        float sway{}, bob{};
        // The spin and scale controller of the body.
        float spinTime{}, spinRate{}, spinEnd{}, spinAngle{};
        bool spinShown{}, exiting{};
    };
    const State& state() const { return current; }

private:
    State current;
    std::optional<unsigned> last;
    std::array<Pose, 6> recent{};

    Pose step(unsigned age, const Kart& kart);
};

// The local offset from the kart, in its horizontal basis, at an update age.
Vec3 localOffset(unsigned age);
// Kart-relative placement: x to the right, y up, z along the horizontal heading.
Vec3 placeOffset(const Kart& kart, Vec3 local);

}  // namespace signal
}  // namespace native::race
