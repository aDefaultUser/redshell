#pragma once

#include <array>
#include <cstdint>

namespace port::page {

enum class Phase : std::uint32_t { uninitialized, inactive, opening, entering, active, leaving, closed };
enum class Edition { pal, retro };

constexpr bool visible(Phase phase) { return phase >= Phase::entering && phase <= Phase::leaving; }

struct Timers {
    std::uint32_t phase = ~0u;
    std::uint32_t total = ~0u;

    constexpr void tick() {
        ++phase;
        ++total;
    }
};

struct State {
    std::int32_t id = -1;
    Phase phase = Phase::uninitialized;
    std::uint8_t pending = 0;
    std::int32_t direction = 0;
    float lastStart = 0;
    float exitDelay = 0;
    Timers frames;
    std::array<std::uint32_t, 2> exitSounds{0, 6};

    constexpr std::uint32_t exitSound() const { return direction == 0 || direction == 1 ? exitSounds[direction] : 0; }
    constexpr void setDirection(std::int32_t requested) {
        if (requested != -1) direction = requested;
    }
    constexpr void skip() { pending = 1; }
    constexpr void startReplace(std::int32_t requested, float delay) {
        setDirection(requested);
        exitDelay = delay;
        skip();
    }
    constexpr void moveTo(Phase next) {
        phase = next;
        frames.phase = ~0u;
    }
    constexpr void activate() {
        moveTo(Phase::opening);
        skip();
        frames.total = ~0u;
    }
};

template <class Controls>
float measure(Controls& controls) {
    float last = 0.f;
    for (auto& control : controls) {
        const float start = control.startFrame();
        if (start > last) last = start;
    }
    return last;
}

template <class Hooks>
void initialize(State& state, std::int32_t id, Hooks& hooks) {
    state.id = id;
    hooks.onInit();
    hooks.resetControls();
    state.lastStart = measure(hooks.children());
    state.phase = Phase::inactive;
}

template <class Hooks>
void activate(State& state, Hooks& hooks) {
    state.activate();
    hooks.resetInput();
    hooks.onActivate();
    hooks.beginInput();
    hooks.enableInput(false);
    hooks.resetControls();
}

template <class Hooks>
void deactivate(State& state, Hooks& hooks) {
    hooks.onDeactivate();
    state.phase = Phase::inactive;
}

// Page hooks may request another transition during the same update.
template <class Page>
bool process(Page& page) {
    bool consumed = false;
    while (page.pending()) {
        consumed = true;
        switch (page.takeTransition()) {
            case Phase::opening:
                page.enter();
                break;
            case Phase::entering:
                page.show();
                break;
            case Phase::active:
                page.leave();
                break;
            case Phase::leaving:
                page.close();
                break;
            default:
                break;
        }
    }
    return consumed;
}

template <class Hooks>
struct Page {
    State& state;
    Hooks& hooks;
    void clearPending() { state.pending = 0; }
    bool pending() const { return state.pending == 1; }
    Phase takeTransition() {
        state.pending = 0;
        return state.phase;
    }
    void enter() {
        state.moveTo(Phase::entering);
        hooks.beforeEnter();
        hooks.transform(state.direction == 0 ? -1.f : 1.f);
    }
    void show() {
        hooks.transform(0.f);
        state.moveTo(Phase::active);
        hooks.enableInput(true);
        hooks.afterEnter();
    }
    void leave() {
        hooks.enableInput(false);
        state.moveTo(Phase::leaving);
        hooks.beforeExit();
        hooks.transform(0.f);
        if (auto sound = state.exitSound()) hooks.exitSound(sound);
    }
    void close() {
        hooks.transform(state.direction == 0 ? 1.f : -1.f);
        state.moveTo(Phase::closed);
        hooks.afterExit();
    }
};

template <class Hooks>
bool process(State& state, Hooks& hooks) {
    Page<Hooks> page{state, hooks};
    return process(page);
}

// Fast-forward runs the remaining phases exactly once, ignoring skip requests from the hooks.
template <class Page>
void finish(Page& page, Phase from, bool close) {
    switch (from) {
        case Phase::opening:
            page.enter();
            [[fallthrough]];
        case Phase::entering:
            page.show();
            if (!close) break;
            [[fallthrough]];
        case Phase::active:
            if (!close) return;
            page.leave();
            [[fallthrough]];
        case Phase::leaving:
            if (!close) return;
            page.close();
            break;
        default:
            return;
    }
    page.clearPending();
}

template <class Hooks>
void finish(State& state, Hooks& hooks, bool close) {
    Page<Hooks> page{state, hooks};
    finish(page, state.phase, close);
}

template <class Hooks>
void calculate(Phase phase, Edition edition, Hooks& hooks) {
    // The visibility gate is tested once. A hook may change phase or replace another hook.
    if (!visible(phase)) return;
    hooks.beforeCalc();
    hooks.controls();
    if (edition == Edition::retro)
        hooks.retroAfterCalc();
    else
        hooks.afterCalc();
    hooks.animate();
}

template <class Hooks>
void processInput(Phase phase, Hooks& hooks) {
    if (phase == Phase::opening || phase == Phase::entering || phase == Phase::leaving) {
        hooks.poll(false);
    } else if (phase == Phase::active) {
        hooks.poll(true);
        if (hooks.sceneState() == 1) hooks.accept();
    }
}

struct Motion {
    double origin, distance;

    constexpr float rate(double duration = 10) const { return static_cast<float>(distance / duration); }
};

constexpr bool animating(Phase phase) { return phase == Phase::entering || phase == Phase::leaving; }

constexpr Motion motion(Phase phase, std::int32_t direction, Motion previous = {}, double center = 0, double left = -1,
                        double right = 1) {
    if (direction == 0) return {phase == Phase::entering ? left : center, right};
    if (direction == 1) return {phase == Phase::entering ? right : center, left};
    return previous;
}

constexpr float elapsed(std::int32_t frame, double delay) {
    return static_cast<float>(double(static_cast<float>(frame)) - delay);
}

struct Animation {
    Phase phase;
    std::int32_t direction;
    float lastStart;
    float distance, rate, origin, frame;
    bool done = true;

    static constexpr Animation begin(const State& state, Motion previous = {}) {
        auto m = motion(state.phase, state.direction, previous);
        return {state.phase,
                state.direction,
                state.lastStart,
                float(m.distance),
                m.rate(),
                float(m.origin),
                elapsed(static_cast<std::int32_t>(state.frames.phase),
                        state.phase == Phase::leaving ? state.exitDelay : 0)};
    }
    static constexpr float interpolate(double origin, double rate, float offset) {
        const float amount = static_cast<float>(rate * double(offset));
        return static_cast<float>(origin + amount);
    }
    template <class Control>
    void apply(Control& control) {
        const bool reverse = direction != 0;
        const double start = control.startFrame();
        const double first = reverse ? static_cast<float>(lastStart - start) : start;
        if (frame <= first) {
            control.solve(origin);
            done = false;
        } else if (frame < static_cast<float>(first + 10.0)) {
            control.solve(interpolate(origin, rate, static_cast<float>(frame - first)));
            done = false;
            if (frame - 1.f <= first) control.onPageEvent(phase == Phase::entering, direction);
        } else {
            control.solve(static_cast<float>(double(origin) + distance));
        }
    }
};

template <class Controls>
void animate(State& page, Controls& controls) {
    if (!animating(page.phase)) return;
    auto animation = Animation::begin(page);
    for (auto& control : controls) animation.apply(control);
    if (animation.done) page.skip();
}

}  // namespace port::page
