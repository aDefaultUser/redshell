#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "navigation.hpp"

namespace port::driver {

using license::Direction;
using license::Input;
using license::Rect;

inline constexpr int pageId = 0x6b;
inline constexpr int classPage = 0x6a;
inline constexpr int vehiclePage = 0x6c;
inline constexpr unsigned heading = 0xd4a;
inline constexpr unsigned confirmationDelay = 78;

enum class Phase { entering, active, leaving, finished };
enum class Action { none, focus, choose, back, costume };

// Indexed by driver ID. Counts include the original at index zero.
// The renderer can supply counts from the active CharaRR catalog.
using CostumeChoices = std::array<unsigned, 24>;
using CostumeCounts = std::array<unsigned, 24>;
inline constexpr CostumeCounts rewindCostumeCounts{7, 5, 6, 7, 6, 5, 7, 6, 7, 7, 5, 7,
                                                   6, 5, 6, 7, 6, 5, 6, 5, 7, 5, 8, 7};

struct Target {
    int page = -1, section = -1;
    unsigned delay{};
    bool backward{};
    int driver = -1;
};

// The layout registers a 2x2 block, then both rows of each extra column.
// The API exposes visual row-major indices and retains gaps for locked slots.
struct Roster {
    bool retro{};

    explicit constexpr Roster(bool isRetro = false, std::uint32_t unlockFlags = 0, int miiBase = 30) : retro(isRetro) {
        constexpr int ids[][8] = {
            {6, 12, 8, 13, 1, 14, 4, 5}, {0, 7, 10, 17, 16, 18, 15, 20}, {11, 2, 19, 23, 9, 22, 3, 21}};
        constexpr int flags[]{-1, -1, -1, -1, 2, 0, -1, -1, -1, -1, -1, -1, 3, 1, -1, 6, -1, 7, 4, 9, 5, 8, 10, 11};
        if (retro) unlockFlags = 0x3fff;
        auto available = [&](int id) { return flags[id] < 0 || (unlockFlags & (1u << flags[id])); };
        for (const auto& group : ids) {
            int unlocked = 0;
            for (int id : group) unlocked += available(id);
            width = std::max(width, (unlocked + 1) / 2);
        }
        if (unlockFlags & 0x3000) width = std::max(3, width);
        const int span = 2 * width;
        slots.fill(-1);
        for (const auto& group : ids) {
            // Fill gaps in registration order from unlocked columns that
            // would otherwise lie outside the current grid.
            int extra = span;
            for (int i = 0; i < span; ++i) {
                int id = group[i];
                if (!available(id)) {
                    while (extra < 8 && !available(group[extra])) ++extra;
                    id = extra < 8 ? group[extra++] : -1;
                }
                slots[length++] = id;
            }
        }
        if (miiBase != 24 && miiBase != 25 && miiBase != 30 && miiBase != 31 && miiBase != 36 && miiBase != 37)
            miiBase = 30;
        if (unlockFlags & (1u << 12)) slots[length++] = miiBase;
        if (unlockFlags & (1u << 13)) slots[length++] = miiBase + 2;
    }
    constexpr int columns() const { return width; }
    constexpr int count() const { return length; }
    constexpr int control(int i) const {
        if (i < 0 || i >= length) return -1;
        if (i >= 6 * width) return i;
        const int row = i / width, col = i % width;
        const int group = (row / 2) * (2 * width);
        return group + (col < 2 ? 2 * (row % 2) + col : 2 * col + row % 2);
    }
    constexpr int index(int ctrl) const {
        if (ctrl < 0 || ctrl >= length) return -1;
        if (ctrl >= 6 * width) return ctrl;
        const int n = ctrl % (2 * width);
        return ctrl - n + (n < 4 ? (n / 2) * width + n % 2 : (n % 2) * width + n / 2);
    }
    constexpr int driver(int i) const {
        const int slot = control(i);
        return slot < 0 ? -1 : slots[slot];
    }
    constexpr unsigned stagger(int i) const {
        if (i < 0 || i >= length) return 0;
        constexpr unsigned compact[]{0, 1, 2, 4, 6, 9}, wide[]{0, 1, 2, 3, 5, 8};
        if (i >= 6 * width) {
            if (width == 3) return 13;
            return i == 24 ? 11 : retro ? 12 : 13;
        }
        if (width == 3 && i == 5) return 0;
        return width == 4 ? wide[i / width] : compact[i / width];
    }
    constexpr unsigned staggerEnd() const {
        // Retro has one more decorative, non-interactive control.
        return retro ? 13 : stagger(length - 1);
    }
    constexpr int find(int id) const {
        if (id < 0) return -1;
        for (int i = 0; i < count(); ++i) {
            const int current = driver(i);
            if (current == id) return i;
            if (current >= 24 && id >= 24 && id < 40 && (id - 24) % 6 / 2 == (current - 24) % 6 / 2) return i;
        }
        return -1;
    }

private:
    int width = 2, length{};
    std::array<int, 26> slots{};
};

constexpr unsigned message(int driver, bool showMiiName = true) {
    if (driver >= 0 && driver < 24) return 9000 + driver;
    if (driver >= 24 && driver < 40) {
        const int suit = (driver - 24) % 6;
        if (suit < 4) return (showMiiName ? 9050 : 9052) + suit / 2;
    }
    return 9999;
}

// The directional input pass uses the preceding tick's pane transforms.
// Account for the one remaining tenth of a slide on the first active tick.
constexpr Rect pane(const Roster& roster, int i, bool firstActive = false, bool backwards = false) {
    if (roster.driver(i) < 0) return {};
    const int width = roster.columns(), row = i / width;
    const int column = i % width + (row == 6 ? (roster.retro ? 1 : width - 2) : 0);
    const bool returning = firstActive && backwards && roster.stagger(i) == 0;
    const bool arriving = firstActive && !backwards && roster.stagger(i) == roster.staggerEnd();
    constexpr float root = 1.000000119f;
    constexpr float spacing[]{190, 115, 94};
    constexpr float radius[]{73.7778091f, 46.8000031f, 41.4000053f};
    constexpr float height[]{25, 21.15f, 20.25f};
    constexpr float tenth = 608.f * (1.f - 9.f * .1f);
    const float center = (width == 2 ? 89.75f : 90.f) + (column - (width - 1) * .5f) * spacing[width - 2];
    float x = (center + (returning ? -tenth : arriving ? tenth : 0)) * root;
    float y = (width == 2 ? 140.f - 55.f * row : 142.f - 50.f * row) * root;
    // Preserve local rounding for the two compact-grid coordinates near zero.
    if (width == 2) {
        if (column == 0 && !arriving && !returning) x = -5.25000143f;
        if (row == 3) y = -25.0000019f;
    }
    const float r = radius[width - 2];
    return {x, y, std::max(x - (x - r), x + r - x), y + height[width - 2] * root - y};
}

inline std::uint32_t score(Rect from, Rect to, Direction dir) {
    if (!dir || from.halfWidth <= 0 || from.halfHeight <= 0 || to.halfWidth <= 0 || to.halfHeight <= 0)
        return license::unreachable;
    const float dx = to.x - from.x, dy = to.y - from.y;
    if (dir.x && dir.y) {
        const auto direct = license::distance(from, to, dir);
        if (direct != license::unreachable) return direct;
        const float x = dir.x * from.halfWidth, y = dir.y * from.halfHeight;
        const float inv = 1.f / std::sqrt(x * x + y * y);
        return 0x80000000u + int((x * inv) * dx + (y * inv) * dy);
    }
    const bool vertical = dir.y != 0;
    const float size = vertical ? from.halfHeight : from.halfWidth;
    const float other = vertical ? to.halfHeight : to.halfWidth;
    float along = vertical ? dir.y * dy : dir.x * dx;
    if (along <= std::max(size, other)) along += vertical ? 456.f : 608.f;
    // Original normalization differs by one ULP on these pane sizes.
    float unit = 1.f;
    if (size == 20.25f || size == 41.4000053f || size == 41.4000015f || size == 21.1500015f)
        unit = 1.000000119f;
    else if (size == 20.2500038f || size == 46.8000031f)
        unit = .99999994f;
    const float across = (vertical ? dx : dy) * unit;
    return static_cast<std::uint32_t>(along * unit + across * across);
}

inline int navigate(const Roster& roster, int from, Direction dir, bool firstActive = false, bool backwards = false) {
    if (!dir || roster.driver(from) < 0) return from;
    auto best = license::unreachable;
    int chosen = from;
    const auto origin = pane(roster, from, firstActive, backwards);
    std::array<std::uint32_t, 26> scores{};
    for (int i = 0; i < roster.count(); ++i) {
        const auto b = pane(roster, i, firstActive, backwards);
        scores[i] = i == from || roster.driver(i) < 0 ? license::unreachable : score(origin, b, dir);
        if (scores[i] < best) {
            best = scores[i];
            chosen = i;
        }
    }
    if (chosen == from) return from;
    for (int i = 0; i < roster.count(); ++i) {
        if (scores[i] >= best + 3) continue;
        const auto a = pane(roster, chosen, firstActive, backwards), b = pane(roster, i, firstActive, backwards);
        const float x = b.x - a.x, y = b.y - a.y;
        if (y > 3 || (y > -3 && (x < -3 || (x < 3 && y > 0)))) chosen = i;
    }
    return chosen;
}

struct Flow {
    bool retro{};
    Roster roster;
    int button{}, driver{}, previous = -1;
    unsigned frame{}, elapsed{};
    Phase phase = Phase::entering;
    Target target{};
    bool pending{}, reverse{};
    license::Buttons buttons{};
    std::array<license::Hover, 26> hover{};
    CostumeChoices choices{};
    CostumeCounts counts{};

    explicit constexpr Flow(bool isRetro = false, std::uint32_t unlockFlags = 0, int miiBase = 30)
        : retro(isRetro), roster(isRetro, unlockFlags, miiBase) {
        counts.fill(1);
        if (retro) counts = rewindCostumeCounts;
        enter();
    }

    constexpr unsigned costume() const { return driver >= 0 && driver < int(choices.size()) ? choices[driver] : 0; }

    constexpr unsigned duration() const { return roster.staggerEnd() + 10; }
    constexpr bool ready() const { return phase == Phase::active && !pending; }
    constexpr bool finished() const { return phase == Phase::finished; }

    constexpr void enter(int rememberedDriver = -1, bool backwards = false, Input initial = {}, Input prior = {}) {
        if (rememberedDriver >= 0) remembered = rememberedDriver;
        button = roster.find(remembered);
        if (button < 0) button = roster.find(0);
        driver = roster.driver(button);
        previous = -1;
        frame = elapsed = 0;
        phase = Phase::entering;
        target = {};
        pending = false;
        reverse = backwards;
        buttons = {};
        // A fresh outfit press can land on the first visible tick. A press
        // held from the previous screen must wait for another edge.
        prevHeld = prior.costumePrev;
        nextHeld = prior.costumeNext;
        cycleCostume(initial);
        hover = {};
        hover[button].state = license::Hover::State::selected;
        animate();
    }

    constexpr float position(int i = -1) const {
        if (phase == Phase::active || finished()) return 0;
        const auto start = roster.stagger(i);
        const int offset = reverse ? int(duration() - 10 - start) : int(start);
        const int delay = phase == Phase::leaving ? int(target.delay) : 0;
        const int local = int(frame) - offset - delay;
        const float travel = local <= 0 ? 0.f : local >= 10 ? 1.f : .1f * local;
        const float value = phase == Phase::entering ? travel - 1 : travel;
        return reverse && value != 0 ? -value : value;
    }

    Action step(Input input) {
        if (finished()) return Action::none;
        ++elapsed;
        if (phase == Phase::entering && elapsed == duration() + 1) {
            phase = Phase::active;
            frame = 0;
        } else if (phase == Phase::active && pending) {
            phase = Phase::leaving;
            pending = false;
            frame = 0;
        } else if (phase == Phase::leaving && frame == duration() + target.delay) {
            phase = Phase::finished;
            return Action::none;
        } else
            ++frame;
        auto action = ready() ? handle(input) : Action::none;
        if (cycleCostume(input) && action == Action::none) action = Action::costume;
        animate();
        return action;
    }

private:
    int remembered{};
    bool prevHeld{}, nextHeld{};

    // Outfit presses are independent of menu repeat and work during slides.
    // Navigation wins focus first. Confirmation freezes the chosen outfit.
    constexpr bool cycleCostume(Input input) {
        const bool prev = input.costumePrev && !prevHeld;
        const bool next = input.costumeNext && !nextHeld;
        prevHeld = input.costumePrev;
        nextHeld = input.costumeNext;
        if (!retro || prev == next || driver < 0 || driver >= int(choices.size()) || counts[driver] < 2 ||
            target.page == vehiclePage)
            return false;
        auto& choice = choices[driver];
        const auto total = counts[driver];
        choice = next ? (choice + 1) % total : (choice ? choice - 1 : total - 1);
        return true;
    }

    constexpr void animate() {
        for (int i = 0; i < roster.count(); ++i) hover[i].advance(button == i, 6.f, 100.f, 92.f);
    }

    Action handle(Input input) {
        const auto edges = buttons.poll(input);
        const int next = navigate(roster, button, edges.move, frame == 0, reverse);
        if (next != button) {
            previous = button;
            button = next;
            driver = roster.driver(button);
            buttons.lock();
            return Action::focus;
        }
        if (edges.confirm) {
            remembered = driver;
            target = {vehiclePage, -1, confirmationDelay, false, driver};
            reverse = false;
            pending = true;
            return Action::choose;
        }
        if (edges.back) {
            target = {classPage, -1, 0, true};
            reverse = pending = true;
            return Action::back;
        }
        return Action::none;
    }
};
}  // namespace port::driver
