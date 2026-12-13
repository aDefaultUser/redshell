#pragma once

#include <array>
#include <cstdint>

namespace port::kart {

struct HopStep {
    float dampedVelocity;
    float velocity;
    float height;
    bool landed;
};

struct Hop {
    float velocity;
    float height;
    float acceleration;

    HopStep advance(float damping, float floor = 0.0f) {
        // Round after damping. Fusing gravity into the product changes the landing frame.
        const float damped = static_cast<float>(double(velocity) * damping);
        const float nextVelocity = static_cast<float>(double(damped) + acceleration);
        const float nextHeight = static_cast<float>(double(height) + nextVelocity);
        const bool landed = nextHeight < floor;
        height = landed ? floor : nextHeight;
        velocity = landed ? floor : nextVelocity;
        return {damped, nextVelocity, nextHeight, landed};
    }
};

struct HopSteering {
    float minimumSpeed;
    bool enabled;

    static HopSteering evaluate(float baseSpeed, float ratio, float speed) {
        const float threshold = static_cast<float>(double(ratio) * baseSpeed);
        return {threshold, !(speed < threshold)};
    }

    constexpr std::int32_t applied(std::int32_t stickX) const { return enabled ? stickX : 0; }
};

struct Rider {
    std::uint32_t flags;
    static constexpr std::uint32_t wheelie = 0x20000000;

    constexpr bool readyToHop() const {
        constexpr std::uint32_t required = 0x80 | 0x40000;
        return (flags & required) == required;
    }

    constexpr bool canHop(std::uint32_t restrictions) const {
        return readyToHop() && !(restrictions & 1);
    }

    constexpr bool inWheelie() const { return (flags & wheelie) != 0; }
    constexpr float speedBonus(float bonus, float base = 0) const { return inWheelie() ? bonus : base; }
};

struct Wheelie {
    std::uint8_t active;
    float pitch;
    std::uint16_t frames;

    void cancel(Rider& rider, float rest = 0.0f) {
        rider.flags &= ~Rider::wheelie;
        *this = {0, rest, 0};
    }

    static constexpr bool fastEnough(float ratio, float minimumRatio, float speed, float stop = 0.0f) {
        return !(ratio < minimumRatio || speed < stop);
    }
};

inline constexpr unsigned boostCount = 6;

struct BoostProfile {
    float speedBonus;
    float acceleration;
    float initialValue;
    float speedLimit;
};

struct BoostEffect {
    float speedFactor;
    float acceleration;
    float speedLimit;

    static constexpr BoostEffect reset(float neutral = 1, float noLimit = -1) {
        return {neutral, neutral, noLimit};
    }
    static constexpr float speedWithBonus(float neutral, float bonus) {
        return static_cast<float>(double(neutral) + bonus);
    }
    constexpr bool boosting(float neutral = 1, float stop = 0) const {
        return speedFactor > neutral || speedLimit > stop;
    }
};

struct BoostChanges {
    bool expired = false;
    bool remaining = false;

    constexpr bool ended() const { return expired && !remaining; }
};

constexpr bool mayActivate(bool active, std::int16_t remaining, std::int32_t duration) {
    return !active || duration > remaining;
}

// Each active slot contributes before its timer runs down, so the highest
// active slot wins even on its last frame. Accessors allow live tuning tables.
template <class Slots>
inline BoostChanges advanceBoosts(Slots& boosts) {
    BoostChanges changes;
    for (unsigned slot = 0; slot < boostCount; ++slot) {
        const std::uint16_t bit = 1u << slot;
        if (!boosts.isActive(slot)) continue;
        boosts.apply(slot);
        const auto frames = static_cast<std::int16_t>(boosts.remaining(slot) - 1);
        boosts.setRemaining(slot, frames);
        if (frames > 0) {
            changes.remaining = true;
        } else {
            boosts.clear(bit);
            changes.expired = true;
        }
    }
    return changes;
}

struct Boosts {
    std::array<BoostProfile, boostCount> profiles{};
    std::array<std::int16_t, boostCount> timers{};
    std::uint16_t active = 0;
    float initialValue = 0;
    BoostEffect effect = BoostEffect::reset();

    void reset(float neutral = 1, float noLimit = -1) {
        // The next update clears active slots with zero timers.
        timers.fill(0);
        effect = BoostEffect::reset(neutral, noLimit);
    }

    bool activate(unsigned slot, std::int32_t duration) {
        if (slot >= boostCount) return false;
        const std::uint16_t bit = 1u << slot;
        if (!mayActivate(active & bit, timers[slot], duration)) return false;
        timers[slot] = static_cast<std::int16_t>(duration);
        active |= bit;
        initialValue = profiles[slot].initialValue;
        return true;
    }

    BoostChanges advance() {
        effect = BoostEffect::reset();
        return advanceBoosts(*this);
    }

    bool isActive(unsigned slot) const { return slot < boostCount && (active & (1u << slot)); }
    std::int16_t remaining(unsigned slot) const { return timers[slot]; }
    void setRemaining(unsigned slot, std::int16_t frames) { timers[slot] = frames; }
    void clear(std::uint16_t bit) { active &= ~bit; }
    void apply(unsigned slot) {
        const auto& profile = profiles[slot];
        effect = {BoostEffect::speedWithBonus(1, profile.speedBonus), profile.acceleration, profile.speedLimit};
    }
};

} // namespace port::kart
