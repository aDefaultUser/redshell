#pragma once

#include <cstdint>

namespace port::session {
enum class Edition { pal, retro };
enum class Phase : std::int32_t { waiting, countdown, running, finishing, finished };
enum class Start { regular, forced, afterCountdown };

struct State {
    Phase phase = Phase::waiting;
    std::uint16_t waitingFrames = 0;
    std::uint32_t elapsed = 0;
    bool exitRequested = false;
    bool forced = false;
    bool timerRunning = false;
    bool monitorActivity = false;
    std::uint32_t frameBit = 0;
};

struct Input {
    Edition edition = Edition::pal;
    std::int32_t mode = 0;
    std::int32_t camera = 0;
    bool requestStart = false;
    bool skipReadiness = false;
    bool playersReady = false;
    bool retroSelectionOverride = false;
    bool demoActive = false;
    bool demoOver = false;
    bool confirmPressed = false;
    std::uint32_t forceThrough = 0;
    std::uint32_t frameMask = 0;
};

struct Events {
    bool startGhosts = false;
    bool resetActivity = false;
    bool preloadRequested = false;
    bool restartSection = false;
};

inline constexpr bool ready(const Input& input) {
    return input.playersReady ||
           (input.edition == Edition::retro && (input.retroSelectionOverride || input.mode >= 7));
}

inline constexpr bool skipCountdown(std::int32_t mode) {
    return mode == 11 || mode == 12;
}

inline constexpr std::int32_t countdown(std::int32_t mode, std::uint32_t elapsed) {
    return skipCountdown(mode) ? 0 : static_cast<std::int32_t>(240u - elapsed);
}

inline constexpr std::uint32_t advanceFrameBit(std::uint32_t bit, std::uint32_t mask) {
    const auto next = (bit >> 1) & mask;
    return next ? next : 0x80000000u;
}

namespace detail {
// The live implementation reads the phase again after callbacks. A callback can end a race.
template<class Race>
inline void update(Race& race) {
    auto start = [&](Start path) {
        const auto mode = race.startGhosts(path);
        race.setActivityMonitor(path, mode >= 7 && mode <= 10);
        const auto camera = race.beginCountdown();
        if (camera >= 2 && camera <= 4) race.startTimerAndPreload(path);
        race.resetElapsed();
    };

    if (race.before(Phase::countdown)) {
        const auto camera = race.waitFrame();
        if (camera == 5) {
            if (race.demoActive()) {
                if (race.shouldExitDemo()) race.restartSection();
                else if (race.waitingFrames() > 60) race.pollDemoExit();
            }
        } else if (race.startRequested() && (race.skipReadiness() || race.playersReady())) {
            start(Start::regular);
        }
    } else {
        race.advanceFrame();
        if (race.before(Phase::running) && race.remaining() <= 0)
            race.startTimerAndPreload(Start::afterCountdown);
    }

    if (race.forced()) {
        if (race.before(Phase::countdown)) start(Start::forced);
        if (race.pastForceLimit()) race.clearForce();
    }
    if (!race.before(Phase::finishing)) race.finish();
}

struct LocalFrame {
    State& state;
    const Input& input;
    Events events;

    bool before(Phase phase) const { return state.phase < phase; }
    std::int32_t waitFrame() {
        ++state.waitingFrames;
        return input.camera;
    }
    bool demoActive() const { return input.demoActive; }
    bool shouldExitDemo() const { return input.demoOver || state.exitRequested; }
    void restartSection() { events.restartSection = true; }
    std::uint16_t waitingFrames() const { return state.waitingFrames; }
    void pollDemoExit() { state.exitRequested = input.confirmPressed; }
    bool startRequested() const { return input.requestStart; }
    bool skipReadiness() const { return input.skipReadiness; }
    bool playersReady() const { return ready(input); }
    std::int32_t startGhosts(Start) {
        events.startGhosts = true;
        return input.mode;
    }
    void setActivityMonitor(Start, bool enabled) {
        events.resetActivity = state.monitorActivity = enabled;
    }
    std::int32_t beginCountdown() {
        state.phase = Phase::countdown;
        return input.camera;
    }
    void startTimerAndPreload(Start) {
        state.timerRunning = true;
        events.preloadRequested = true;
        state.phase = Phase::running;
    }
    void resetElapsed() { state.elapsed = 0; }
    void advanceFrame() {
        ++state.elapsed;
        state.frameBit = advanceFrameBit(state.frameBit, input.frameMask);
    }
    std::int32_t remaining() const { return countdown(input.mode, state.elapsed); }
    bool forced() const { return state.forced; }
    bool pastForceLimit() const { return state.elapsed > input.forceThrough; }
    void clearForce() { state.forced = false; }
    void finish() { state.phase = Phase::finished; }
};
}  // namespace detail

// Inputs reflect the current frame after the player and course updates.
// A preload request is distinct from the resource manager actually loading a course.
inline Events advance(State& state, const Input& input) {
    detail::LocalFrame frame{state, input, {}};
    detail::update(frame);
    return frame.events;
}
}  // namespace port::session
