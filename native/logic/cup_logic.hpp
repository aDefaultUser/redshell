#pragma once

#include <array>
#include <cmath>
#include <cstdint>

#include "navigation.hpp"

namespace port::cup {

using license::Direction;
using license::Input;
using license::Rect;

inline constexpr int pageId = 0x6e, driftPage = 0x6d, confirmationPage = 0x4b, raceSection = 0x19, racePage = 7;
inline constexpr unsigned heading = 0xd4c, confirmHeading = 0xdde, footer = 0xd20;
inline constexpr int leftArrow = 8, rightArrow = 9, retroCount = 79;
inline constexpr unsigned sceneTime = 86, sectionTime = 101, introTime = 104;
using Grid = std::array<int, 8>;
using Tracks = std::array<int, 4>;

enum class Phase { entering, active, leaving, loading, finished };
enum class Action { none, focus, scroll, choose, cancel, accept, back, load, scene, intro };

// Measured load times for the opening race of each cup with the supplied
// PAL disc and Retro Rewind pack. The section always begins at tick 101.
constexpr unsigned firstRaceIntro(bool retro, int cup) {
    if (!retro) return cup == 5 ? introTime - 1 : introTime;
    if (cup == 22 || cup == 24) return introTime + 1;
    constexpr int shorter[] = {4, 5, 7, 13, 16, 20, 27, 33, 38, 47, 48, 61, 63, 71, 75};
    for (int i : shorter)
        if (cup == i) return introTime - 1;
    return introTime;
}

constexpr unsigned gridGap(bool retro, int cup) {
    return retro && (cup == 22 || cup == 24) ? 3 : 2;
}

// Cup indices match the resource loader. Retro's track numbers are pack IDs,
// separate from the retail slots that supply music and course behavior.
constexpr Tracks courses(bool retro, int cup) {
    constexpr std::array<Tracks, 8> retail{{{8, 1, 2, 4},
                                            {0, 5, 6, 7},
                                            {9, 15, 11, 3},
                                            {14, 10, 12, 13},
                                            {16, 20, 25, 26},
                                            {27, 31, 23, 18},
                                            {21, 30, 29, 17},
                                            {24, 22, 19, 28}}};
    if (cup < 0 || cup >= (retro ? retroCount : 8)) return {-1, -1, -1, -1};
    if (!retro) return retail[cup];
    int first = 0x100 + 4 * cup;
    return {first, first + 1, first + 2, first + 3};
}

constexpr unsigned cupLabel(bool retro, int cup) { return cup < 0 ? 0u : (retro ? 0x10000u : 0x23f0u) + cup; }

constexpr unsigned courseLabel(bool retro, int track) {
    return track < 0 ? 0u : (retro ? 0x20000u - 0x100u : 0x2454u) + track;
}

constexpr unsigned cupMask(unsigned engineClass, std::uint32_t unlocks) {
    unsigned mask = 0x33;
    if (engineClass < 4) {
        constexpr int slots[] = {2, 3, 6, 7};
        for (unsigned i = 0; i < 4; ++i)
            if (unlocks & (1u << (14 + 4 * i + engineClass))) mask |= 1u << slots[i];
    }
    return mask;
}

constexpr Grid layout(bool retro, int first, unsigned mask = 0x33) {
    Grid result{};
    for (int i = 0; i < 8; ++i) result[i] = retro ? (first + i + retroCount) % retroCount : (mask & (1u << i)) ? i : -1;
    return result;
}

constexpr Rect pane(bool retro, int slot) {
    if (slot == leftArrow) return {-130.000015f, 99.2000122f, 17.3630829f, 40.6800079f};
    if (slot == rightArrow) return {247.902588f, 99.8666763f, 18.5420532f, 41.5333481f};
    const int column = retro ? slot / 2 : slot % 4;
    const int row = retro ? slot % 2 : slot / 4;
    constexpr float scale = 1.000000119f;
    return {(80 * column - (retro ? 59 : 19)) * scale, (150 - row * 66) * scale, 34.6500092f, 31.0500031f};
}

inline std::uint32_t score(bool retro, Rect a, Rect b, Direction d) {
    auto direct = license::distance(a, b, d);
    if (direct != license::unreachable) return direct;
    const float dx = b.x - a.x, dy = b.y - a.y;
    if (!d.x) return static_cast<std::uint32_t>(456.f + d.y * dy + dx * dx);
    if (!d.y) return retro ? license::unreachable : static_cast<std::uint32_t>(608.f + d.x * dx + dy * dy);
    const float x = d.x * a.halfWidth, y = d.y * a.halfHeight;
    const float inv = 1.f / std::sqrt(x * x + y * y);
    return 0x80000000u + int((x * inv) * dx + (y * inv) * dy);
}

inline int navigate(bool retro, const Grid& grid, int from, Direction d) {
    if (!d || from < 0 || from >= (retro ? 10 : 8)) return from;
    // A focused arrow handles an outward direction itself, including diagonals.
    if ((from == leftArrow && d.x < 0) || (from == rightArrow && d.x > 0)) return from;
    const auto origin = pane(retro, from);
    auto best = license::unreachable;
    int next = from;
    for (int i = 0; i < (retro ? 10 : 8); ++i) {
        if (i == from || (i < 8 && grid[i] < 0)) continue;
        auto cost = score(retro, origin, pane(retro, i), d);
        if (cost < best) {
            best = cost;
            next = i;
        }
    }
    return next;
}

struct Target {
    int page = -1, section = -1, cup = -1;
    Tracks tracks{-1, -1, -1, -1};
    bool backward{};
};

constexpr float position(Phase phase, unsigned frame, int offset, bool reverse, int delay) {
    if (phase != Phase::entering && phase != Phase::leaving) return 0;
    int t = int(frame) - offset - delay;
    float progress = t <= 0 ? 0.f : t >= 10 ? 1.f : .1f * t;
    float value = phase == Phase::entering ? progress - 1.f : progress;
    return reverse && value != 0 ? -value : value;
}

struct Dialog {
    Phase phase = Phase::finished;
    unsigned elapsed{}, frame{};
    int sinceClick = -1, sinceLeave = -1;
    bool accepted{}, reverse{};
    license::Buttons buttons{};

    constexpr bool visible() const { return phase != Phase::finished; }
    constexpr bool ready() const { return phase == Phase::active && sinceClick < 0; }
    constexpr unsigned delay() const { return accepted ? 41 : 0; }
    constexpr float position(unsigned control) const {
        return cup::position(phase, frame, (control == 2) != reverse ? 10 : 0, reverse,
                             phase == Phase::leaving ? int(delay()) : 0);
    }

    constexpr Action step(Input input) {
        ++elapsed;
        if (phase == Phase::entering && elapsed == 21) {
            phase = Phase::active;
            frame = 0;
        } else if (phase == Phase::active && sinceClick == 0) {
            phase = Phase::leaving;
            frame = 0;
            sinceLeave = 0;
        } else if (phase == Phase::leaving && frame == 20 + delay()) {
            phase = Phase::finished;
            return Action::none;
        } else {
            ++frame;
            if (phase == Phase::leaving) ++sinceLeave;
        }
        if (sinceClick >= 0) ++sinceClick;
        if (!ready()) return Action::none;
        const auto edges = buttons.poll(input);
        if (!edges.confirm && !edges.back) return Action::none;
        accepted = edges.confirm;
        reverse = !accepted;
        sinceClick = 0;
        return accepted ? Action::accept : Action::cancel;
    }
};

// The section manager fades from the first tick of the departing cup page.
// Scene creation, section initialization and the first race update are distinct.
constexpr unsigned transitionAlpha(int sinceAccept, unsigned intro = introTime) {
    if (sinceAccept < 63) return 0;
    if (sinceAccept < 83) return unsigned(sinceAccept - 63) * 255 / 20;
    if (unsigned(sinceAccept) < intro) return 255;
    const auto age = unsigned(sinceAccept) - intro;
    return age >= 20 ? 0 : 255 - age * 255 / 20;
}

struct Flow {
    bool retro{};
    Grid visible{};
    int focus{}, selected{}, previous = -1;
    int sinceScroll = -1, sinceClick = -1, sinceLeave = -1, sinceMove = -1, sinceAccept = -1;
    unsigned frame{}, elapsed{}, engineClass{};
    bool reverse{};
    Phase phase = Phase::entering;
    Target target{};
    Dialog dialog{};
    license::Buttons buttons{};
    int rememberedCup{}, rememberedSlot{};
    unsigned intro = introTime;

    explicit constexpr Flow(bool isRetro = false) : retro(isRetro) { enter(); }

    // A preview move alone does not replace the remembered cup. Opening the
    // confirmation does, even if the player subsequently cancels it.
    constexpr void enter(int remembered = -1, unsigned speed = 0, std::uint32_t unlocks = 0) {
        engineClass = speed;
        if (remembered >= 0 && remembered < (retro ? retroCount : 8) && remembered != rememberedCup) {
            rememberedCup = remembered;
            rememberedSlot = remembered % 8;
        }
        visible = layout(retro, rememberedCup - rememberedSlot, cupMask(speed, unlocks));
        focus = retro ? rememberedSlot : visible[rememberedCup] < 0 ? 0 : rememberedCup;
        selected = visible[focus];
        intro = introTime;
        previous = sinceScroll = sinceClick = sinceLeave = sinceMove = sinceAccept = -1;
        frame = elapsed = 0;
        reverse = false;
        phase = Phase::entering;
        target = {};
        dialog = {};
        buttons = {};
        opening = false;
    }
    constexpr bool ready() const {
        return phase == Phase::active && !reverse && !opening && !dialog.visible() && sinceAccept < 0;
    }
    constexpr bool finished() const { return phase == Phase::finished; }
    constexpr unsigned message() const { return retro ? 0 : footer; }
    constexpr unsigned fadeAlpha() const { return transitionAlpha(sinceAccept, intro); }
    constexpr int rawId() const { return selected + (retro ? 0x40 : 0); }
    constexpr float position(unsigned control) const {
        return cup::position(phase, frame, (control == 1) != reverse ? 4 : 0, reverse, 0);
    }

    // enter() is logical tick zero. Each step advances both the underlying
    // cup controls and, when present, the independent confirmation overlay.
    Action step(Input input) {
        if (finished()) return Action::none;
        ++elapsed;
        ++frame;
        if (sinceMove >= 0) ++sinceMove;
        if (sinceScroll >= 0) ++sinceScroll;
        if (sinceClick >= 0) ++sinceClick;
        if (sinceLeave >= 0) ++sinceLeave;
        if (sinceAccept >= 0) ++sinceAccept;
        if (phase == Phase::entering && elapsed == 15) {
            frame = 0;
            phase = Phase::active;
        }
        if (phase == Phase::leaving && frame == 15) {
            if (reverse) {
                phase = Phase::finished;
                return Action::none;
            }
            phase = Phase::loading;
            frame = 0;
        }
        if (phase == Phase::loading) {
            if (sinceAccept == int(sceneTime)) return Action::scene;
            if (sinceAccept >= int(intro)) {
                phase = Phase::finished;
                return Action::intro;
            }
            return Action::none;
        }
        if (phase == Phase::active && reverse) {
            leave();
            return Action::none;
        }
        if (opening) {
            opening = false;
            dialog = {};
            dialog.phase = Phase::entering;
            return Action::none;
        }
        if (dialog.visible()) {
            auto action = dialog.step(input);
            if (action == Action::accept) sinceAccept = 0;
            if (dialog.visible()) return action;
            if (dialog.accepted) {
                leave();
                return Action::load;
            }
            target = {};
            sinceClick = -1;
            buttons = {};
        }
        if (!ready()) return Action::none;
        const auto edges = buttons.poll(input);
        const int next = navigate(retro, visible, focus, edges.move);
        if (next != focus) {
            previous = focus;
            focus = next;
            sinceMove = 0;
            buttons.lock();
            if (focus >= leftArrow) return scroll();
            selected = visible[focus];
            return Action::focus;
        }
        if (focus >= leftArrow && (edges.confirm || edges.move.x == (focus == leftArrow ? -1 : 1))) return scroll();
        if (edges.confirm) {
            rememberedCup = selected;
            rememberedSlot = focus;
            intro = firstRaceIntro(retro, selected);
            target = {-1, raceSection, selected, courses(retro, selected)};
            opening = true;
            sinceClick = 0;
            return Action::choose;
        }
        if (edges.back) {
            target.page = driftPage;
            target.backward = reverse = true;
            return Action::back;
        }
        return Action::none;
    }

private:
    bool opening{};

    constexpr Action scroll() {
        const int offset = focus == leftArrow ? -2 : 2;
        visible = layout(true, visible[0] + offset);
        selected = (selected + offset + retroCount) % retroCount;
        sinceScroll = 0;
        return Action::scroll;
    }

    constexpr void leave() {
        phase = Phase::leaving;
        frame = 0;
        sinceLeave = 0;
    }
};

}  // namespace port::cup
