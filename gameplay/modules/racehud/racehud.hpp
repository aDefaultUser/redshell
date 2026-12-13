#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace port::racehud {

using std::int32_t;
using std::uint32_t;
using std::uint8_t;

enum class Phase : uint32_t { appearing, shown, disappearing, hidden };
struct Fade {
    Phase phase;
    float progress;
};

struct Transition {
    Fade result;
    float signedProgress{};
    float next{};
    bool complete{};
};

// The last appearance update snaps to -1, which is also the starting point for hiding.
inline Transition advance(Fade fade, float amount = .05f, float hidden = 0, float shown = -1, float end = 1) {
    if (fade.phase == Phase::shown) return {{Phase::shown, shown}};
    if (fade.phase == Phase::hidden) return {{Phase::hidden, hidden}};
    const bool entering = fade.phase == Phase::appearing;
    const float magnitude = std::fabs(fade.progress);
    const float start = entering ? magnitude : -magnitude;
    const float next = static_cast<float>(double(start) + amount);
    const bool complete = next >= (entering ? end : hidden);
    const Fade target = entering ? Fade{Phase::shown, shown} : Fade{Phase::hidden, hidden};
    return {complete ? target : Fade{fade.phase, next}, start, next, complete};
}

struct Animation {
    bool active{};
    bool hasTrack{};
    float speed{};
    float savedSpeed{};
};

inline void synchronize(Animation& animation, bool paused, float idle = 0) {
    if (paused) {
        if (animation.active && animation.savedSpeed == idle && animation.speed != idle) {
            animation.active = false;
            animation.savedSpeed = animation.speed;
        }
    } else if (animation.savedSpeed != idle) {
        if (animation.hasTrack) animation.active = true;
        animation.speed = animation.savedSpeed;
        animation.savedSpeed = idle;
    }
}

template <class Control>
void process(Control& control) {
    for (int32_t i = 0; i < control.count(i); ++i) control.sync(i);
    // The second call rechecks the condition after the first callback has run.
    if (!control.enabled(false)) return;
    if (control.enabled(true)) {
        if (control.show()) {
            if (control.phase() == Phase::hidden) control.setPhase(Phase::appearing);
        } else if (control.hide() && control.phase() != Phase::hidden) {
            control.setPhase(Phase::disappearing);
        }
    }
    const Phase phase = control.phase();
    if (phase <= Phase::hidden) control.update(phase);
}

struct LocalControl {
    std::span<Animation> animations;
    bool paused, visible, requestShow, requestHide;
    Fade fade;
    int32_t count(int32_t) const { return static_cast<int32_t>(animations.size()); }
    void sync(int32_t i) { synchronize(animations[i], paused); }
    bool enabled(bool) const { return visible; }
    bool show() const { return requestShow; }
    bool hide() const { return requestHide; }
    Phase phase() const { return fade.phase; }
    void setPhase(Phase state) { fade.phase = state; }
    void update(Phase state) { fade = advance({state, fade.progress}).result; }
};

constexpr bool usesPagePlayer(int32_t section) {
    return section == 106 || section == 107 || section == 110 || section == 111;
}

constexpr uint32_t timerPlayer(uint32_t resolved) { return static_cast<uint8_t>(resolved); }

template <class Page, class Config>
uint32_t playerId(int32_t section, Page page, Config config) {
    if (usesPagePlayer(section)) return page().value_or(UINT32_MAX);
    return timerPlayer(config());
}

template <class Selected>
uint32_t retroPlayer(uint32_t original, bool overridePlayer, Selected selected) {
    return overridePlayer ? static_cast<uint8_t>(selected()) : original;
}

constexpr bool countDownMode(uint32_t mode) { return mode == 3 || mode == 9 || mode == 10; }
constexpr bool versusMode(int32_t mode) { return mode == 7 || mode == 8; }

struct Time {
    std::uint16_t minutes;
    uint8_t seconds;
    std::uint16_t milliseconds;
    uint8_t valid;
    constexpr bool operator==(const Time&) const = default;

    constexpr Time display() const {
        if (minutes > 99) return {99, 59, 999, valid};
        return {minutes, std::min<uint8_t>(seconds, 99), std::min<std::uint16_t>(milliseconds, 999), valid};
    }

    constexpr std::array<unsigned, 7> digits() const {
        const auto t = display();
        return {t.minutes / 10u,     t.minutes % 10u,       t.seconds / 10u,
                t.seconds % 10u,     t.milliseconds / 100u, (t.milliseconds / 10u) % 10u,
                t.milliseconds % 10u};
    }
};

template <class Cache, class SetDigit>
void refresh(Time time, Cache cache, SetDigit setDigit) {
    if (!time.valid) return;
    cache(time, time.display());
    const auto digits = time.digits();
    for (unsigned i = 0; i < digits.size(); ++i) setDigit(i, digits[i]);
}

}  // namespace port::racehud
