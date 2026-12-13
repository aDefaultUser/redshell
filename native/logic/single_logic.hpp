#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include "navigation.hpp"

namespace port::single {

using license::Direction;
using license::Input;
using license::Rect;

inline constexpr int sectionId = 0x48;
inline constexpr int pageId = 0x69;
inline constexpr int noticePage = 0x4d;
inline constexpr unsigned noticeMessage = 0x816;

// After the outgoing page's last update, emit this many loading updates.
// Keep the usual two-frame presentation queue on both sides of the change.
inline constexpr unsigned loadFromTop = 80;
inline constexpr unsigned loadToTop = 11;

constexpr int fadeOut(unsigned sinceClick, unsigned delay = 31) {
    return sinceClick <= delay ? 0 : int(255 * std::min(20u, sinceClick - delay) / 20);
}

constexpr int fadeIn(unsigned tick) { return 255 - fadeOut(tick, 0); }

enum class Phase { entering, active, leaving, finished };
enum class Action { none, focus, choose, settings, back, notice };
enum class Mode { none, grandPrix, timeTrial, versus, battle, timeTrial200 };

struct Target {
    int page = -1;
    int section = -1;
    unsigned delay{};
    bool backward{};
    Mode mode = Mode::none;
    unsigned racers{};
};

constexpr Target choose(bool retro, int button) {
    switch (button) {
        case 0:
            return {0x6a, -1, 31, false, Mode::grandPrix, 12};
        case 1:
            return {0x6b, -1, 31, false, Mode::timeTrial, 1};
        case 2:
            return {0x72, -1, 31, false, Mode::versus, 12};
        case 3:
            return {0x75, -1, 31, false, Mode::battle, 12};
        case 4:
            if (retro) return {0x6b, -1, 31, false, Mode::timeTrial200, 1};
            break;
        case 5:
            if (retro) return {0x108, -1, 31};
            break;
    }
    return {};
}

struct RaceSetup {
    enum class Role { player = 0, cpu = 1, unused = 5 };
    unsigned engineClass{}, mode{}, gameType{};
    std::array<Role, 12> roles{};
};

// Grand Prix and VS retain the class until the next page chooses one.
constexpr void apply(const Target& target, RaceSetup& setup) {
    switch (target.mode) {
        case Mode::none:
            return;
        case Mode::grandPrix:
            setup.mode = 0;
            break;
        case Mode::versus:
            setup.mode = 1;
            break;
        case Mode::timeTrial:
        case Mode::timeTrial200:
            setup.mode = 2;
            setup.engineClass = target.mode == Mode::timeTrial ? 2 : 1;
            break;
        case Mode::battle:
            setup.mode = 3;
            setup.engineClass = 0;
            break;
    }
    setup.gameType = setup.mode == 2 ? 0 : 5;
    setup.roles[0] = RaceSetup::Role::player;
    for (unsigned i = 1; i < setup.roles.size(); ++i)
        setup.roles[i] = i < target.racers ? RaceSetup::Role::cpu : RaceSetup::Role::unused;
}

constexpr unsigned message(bool retro, int button) {
    switch (button) {
        case 0:
            return 0xbea;
        case 1:
            return retro ? 0x2820 : 0xbeb;
        case 2:
            return 0xbec;
        case 3:
            return 0xbee;
        case 4:
            return retro ? 0x2821 : 0;
        case 5:
            return retro ? 0x2901 : 0;
        default:
            return 0;
    }
}

constexpr int count(bool retro) { return retro ? 6 : 4; }

// The 200cc layout splits the second row into two hit panes.
using Bounds = std::array<Rect, 6>;

constexpr Bounds bounds(bool retro, bool firstReturnTick = false) {
    constexpr float root = 1.000000119f;
    // Hit testing uses the previous layout. Controls with no stagger still
    // have one tenth of a screen to travel on the first tick after Back.
    const float slide = firstReturnTick ? -608.f * (1.f - 9.f * .1f) : 0.f;
    auto pane = [](float x, float y, float scale = 1.f) {
        const float radius = 226.5f * (scale * root * (608.f / 832.f));
        const auto center = x * root;
        const float extent = std::max(center - (center - radius), center + radius - center);
        y *= root;
        return Rect{center, y, extent, (y + 35.f * root) - y};
    };
    return {{pane(slide, 129),
             retro ? pane(slide - 85, 49, .48f) : pane(0, 49),
             pane(0, -31),
             pane(0, -111),
             pane(slide + 85, 49, .48f),
             {260.800018f, 180.800018f, 30.6000061f, 30.6000061f}}};
}

inline std::uint32_t score(bool retro, const Bounds& panes, int from, int to, Direction direction) {
    if (!direction || from == to || from < 0 || to < 0 || from >= count(retro) || to >= count(retro))
        return license::unreachable;
    if (retro && !direction.x) {
        // A vertical move from GP or VS prefers the standard time trial.
        // Both trial buttons and Settings return directly to GP or VS.
        if ((from == 0 && direction.y < 0 && to == 1) || (from == 2 && direction.y > 0 && to == 1) ||
            ((from == 1 || from >= 4) && to == (direction.y > 0 ? 0 : 2)))
            return 1;
    }
    const auto& a = panes[from];
    const auto& b = panes[to];
    const auto direct = license::distance(a, b, direction);
    if (direct != license::unreachable) return direct;
    const float dx = b.x - a.x, dy = b.y - a.y;
    if (direction.x && direction.y) {
        // For diagonals outside the cone, prefer the farthest pane behind
        // the cursor as a wrap target after all direct candidates.
        float x = direction.x * a.halfWidth, y = direction.y * a.halfHeight;
        const float inv = 1.f / std::sqrt(x * x + y * y);
        return 0x80000000u + int((x * inv) * dx + (y * inv) * dy);
    }
    if (direction.x && !retro) return license::unreachable;
    const float along = direction.y ? 456.f + direction.y * dy : 608.f + direction.x * dx;
    const float across = direction.y ? dx : dy;
    // The layout's vertical unit vector for 35-unit panes rounds one
    // float above one. This matters at the wrap seam (216 vs 215).
    const auto unit = direction.y && a.halfHeight == 35.f ? 1.f + std::numeric_limits<float>::epsilon() : 1.f;
    return static_cast<std::uint32_t>(along * unit + (across * unit) * (across * unit));
}

inline int navigate(bool retro, int from, Direction direction, bool firstReturnTick = false) {
    if (!direction || from < 0 || from >= count(retro)) return from;
    const auto panes = bounds(retro, firstReturnTick);
    auto best = license::unreachable;
    int chosen = from;
    std::array<std::uint32_t, 6> scores{};
    for (int i = 0; i < count(retro); ++i) {
        scores[i] = score(retro, panes, from, i, direction);
        if (scores[i] < best) {
            best = scores[i];
            chosen = i;
        }
    }
    if (chosen == from) return from;
    for (int i = 0; i < count(retro); ++i) {
        if (scores[i] >= best + 3) continue;
        const float x = panes[i].x - panes[chosen].x;
        const float y = panes[i].y - panes[chosen].y;
        if (y > 3 || (y > -3 && (x < -3 || (x < 3 && y > 0)))) chosen = i;
    }
    return chosen;
}

struct Flow {
    bool retro{};
    int button{}, previous = -1;
    unsigned frame{}, elapsed{};
    Phase phase = Phase::entering;
    Target target{};
    bool pending{}, reverse{};
    bool timeTrialBlocked{}, notice{}, fastNavigation{};
    license::Buttons buttons{};

    explicit constexpr Flow(bool isRetro = false) : retro(isRetro) {}

    constexpr void enter(int remembered = 0, bool backwards = false, bool fast = false) {
        const auto blocked = timeTrialBlocked;
        *this = Flow(retro);
        timeTrialBlocked = blocked;
        if (remembered >= 0 && remembered < count(retro)) button = remembered;
        reverse = backwards;
        fastNavigation = fast && retro;
    }

    constexpr bool ready() const { return phase == Phase::active && !pending && !notice && (reverse || elapsed >= 22); }
    constexpr bool finished() const { return phase == Phase::finished; }
    constexpr void dismissNotice() {
        notice = false;
        buttons = {};
    }

    // enter() owns age zero. A regular page return skips the section fade.
    Action step(Input input) {
        if (finished() || notice) return Action::none;
        ++elapsed;
        if (phase == Phase::entering && elapsed == (fastNavigation ? 1u : 16u)) {
            phase = Phase::active;
            frame = 0;
        } else if (phase == Phase::active && pending) {
            phase = Phase::leaving;
            frame = 0;
            pending = false;
        } else if (phase == Phase::leaving && (fastNavigation || frame == 15 + target.delay)) {
            phase = Phase::finished;
            return Action::none;
        } else
            ++frame;
        if (!ready()) return Action::none;

        const auto edges = buttons.poll(input);
        const int next = navigate(retro, button, edges.move, reverse && !fastNavigation && frame == 0);
        if (next != button) {
            previous = button;
            button = next;
            buttons.lock();
            return Action::focus;
        }
        if (edges.confirm) {
            if (timeTrialBlocked && (button == 1 || button == 4)) {
                notice = true;
                return Action::notice;
            }
            target = choose(retro, button);
            reverse = false;
            pending = true;
            return button == 5 ? Action::settings : Action::choose;
        }
        if (edges.back) {
            target = {-1, 0x41, 0, true};
            reverse = pending = true;
            return Action::back;
        }
        return Action::none;
    }
};

}  // namespace port::single
