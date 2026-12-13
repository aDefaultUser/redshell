#pragma once

#include <array>
#include <cstdint>

#include "navigation.hpp"

namespace port::top {

using license::Direction;
using license::Input;
using Bounds = std::array<license::Rect, 8>;

// Four large panels share the first seven button positions. Retro omits the
// channel panel and centers the two remaining buttons on the lower row.
constexpr int panelFor(int button) {
    if (button == 0) return 0;
    if (button >= 1 && button <= 3) return 1;
    if (button == 4 || button == 5) return 2;
    if (button == 6) return 3;
    if (button == 7) return 4;
    return 5;
}

constexpr int subFor(int button) { return button >= 1 && button <= 3 ? button - 1 : button == 5 ? 1 : 0; }

constexpr int buttonFor(int panel, int sub) {
    if (panel == 0) return 0;
    if (panel == 1 && sub >= 0 && sub < 3) return 1 + sub;
    if (panel == 2 && sub >= 0 && sub < 2) return 4 + sub;
    if (panel == 3) return 6;
    if (panel == 4) return 7;
    return -1;
}

constexpr int initialButton(bool retro, int remembered = -1, int previousSection = -1) {
    if (remembered >= 0 && remembered <= 7 && !(retro && remembered == 6)) return remembered;
    if (previousSection >= 0x55 && previousSection <= 0x57) return 4;
    if (previousSection >= 0x5b && previousSection <= 0x5d) return 5;
    if (!retro && previousSection >= 0x7a && previousSection <= 0x7c) return 6;
    return 0;
}

// The animated pictures grow when selected, but the hit panes stay fixed.
constexpr Bounds bounds(bool retro) {
    return {{{-135.000015f, 68.8000107f, 67.3904419f, 36.1584015f},
             {86.4000092f, 68.8000107f, 21.7531738f, 36.5350571f},
             {135.000015f, 68.8000107f, 21.7531738f, 36.5350571f},
             {183.600021f, 68.8000107f, 21.7531738f, 36.5350571f},
             {retro ? -37.8000031f : -172.800018f, -93.2000046f, 35.3200531f, 36.1584015f},
             {retro ? 37.8000031f : -97.2000122f, -93.2000046f, 35.3200531f, 36.1584015f},
             {135.000015f, -93.2000046f, 68.5624542f, 36.1584015f},
             {240.800034f, 195.800034f, 30.6000061f, 30.6000061f}}};
}

inline int navigate(bool retro, int from, Direction direction) {
    if (!direction || from < 0 || from > 7) return from;
    const auto panes = bounds(retro);
    int chosen = from;
    auto best = license::unreachable;
    for (int i = 0; i < 8; ++i) {
        if (i == from || (retro && i == 6)) continue;
        const auto score = license::distance(panes[from], panes[i], direction);
        if (score < best) {
            best = score;
            chosen = i;
        }
    }
    return chosen;
}

enum class Phase { entering, active, leaving, finished };
enum class Action { none, focus, single, multi, settings, back, blocked };

struct Target {
    int page = -1, section = -1;
    unsigned players{}, delay{};
    bool backward{};
};

constexpr Target choose(int button) {
    if (button == 0) return {-1, 0x48, 1, 31};
    if (button >= 1 && button <= 3) return {-1, 0x54, unsigned(button + 1), 31};
    if (button == 7) return {-1, 0x47, 1, 0};
    // Online and channel controls can receive focus but are inert offline.
    return {};
}

struct Flow {
    bool retro{};
    int button{}, previous = -1;
    unsigned frame{}, elapsed{};
    Phase phase = Phase::entering;
    Target target{};
    bool pending{}, reverse{};
    license::Buttons buttons{};

    explicit constexpr Flow(bool isRetro = false) : retro(isRetro) {}

    constexpr void enter(int remembered = -1, bool backwards = false, int previousSection = -1) {
        *this = Flow(retro);
        button = initialButton(retro, remembered, previousSection);
        reverse = backwards;
    }

    constexpr int panel() const { return panelFor(button); }
    constexpr int subButton() const { return subFor(button); }
    // On re-entry the section fade holds input for eight active frames.
    constexpr bool ready() const { return phase == Phase::active && !pending && (!reverse || frame >= 8); }
    constexpr bool finished() const { return phase == Phase::finished; }

    // Call enter() on the logical activation tick. The first step advances to
    // tick 1. New focus and requests are visible on the same input tick.
    Action step(Input input) {
        if (finished()) return Action::none;
        ++elapsed;
        if (phase == Phase::entering && elapsed == 14) {
            phase = Phase::active;
            frame = 0;
        } else if (phase == Phase::active && pending) {
            phase = Phase::leaving;
            pending = false;
            frame = 0;
        } else if (phase == Phase::leaving && frame == 13 + target.delay) {
            phase = Phase::finished;
            return Action::none;
        } else {
            ++frame;
        }
        if (!ready()) return Action::none;
        const auto edges = buttons.poll(input);
        const auto next = navigate(retro, button, edges.move);
        if (next != button) {
            previous = button;
            button = next;
            buttons.lock();
            return Action::focus;
        }
        if (edges.confirm) {
            target = choose(button);
            if (target.section < 0) return Action::blocked;
            reverse = false;
            pending = true;
            if (button == 0) return Action::single;
            if (button == 7) return Action::settings;
            return Action::multi;
        }
        if (edges.back) {
            target = {0x65, -1, 0, 0, true};
            reverse = pending = true;
            return Action::back;
        }
        return Action::none;
    }
};

}  // namespace port::top
