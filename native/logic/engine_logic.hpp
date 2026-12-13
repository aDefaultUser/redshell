#pragma once

#include <array>
#include <cmath>
#include <cstdint>

#include "navigation.hpp"

namespace port::engine {

using license::Direction;
using license::Input;
using license::Rect;

inline constexpr int pageId = 0x6a;
inline constexpr int singlePage = 0x69;
inline constexpr int characterPage = 0x6b;
inline constexpr unsigned heading = 0xd49;
inline constexpr unsigned switchMessage = 0xbc4;

enum class Phase { entering, active, leaving, finished };
enum class Action { none, focus, choose, back, change };
enum class Vehicles { karts, bikes, both };

struct Unlocks {
    bool mixed50{}, mixed100{}, fourth{};

    static constexpr Unlocks fromFlags(std::uint32_t low, std::uint32_t high) {
        return {bool(low & (1u << 30)), bool(low & (1u << 31)), bool(high & (1u << 20))};
    }
};

struct Choice {
    int id = -1;
    unsigned cc{};
    Vehicles vehicles = Vehicles::both;
    unsigned engineClass{}, cpuMode{};
    bool mirror{};

    constexpr unsigned label() const { return id < 0 ? 0 : 0xbbe + id; }
    constexpr unsigned message() const { return id < 0 ? 0 : 0xbf4 + id; }
    constexpr bool operator==(const Choice&) const = default;
};

// The mod changes the displayed speeds and reorders the rows. The underlying
// class and CPU fields still use the original three numeric values.
constexpr Choice choice(bool retro, int id) {
    constexpr unsigned standard[] = {50, 100, 150, 150, 50, 100};
    constexpr unsigned rewind[] = {500, 200, 150, 100, 500, 200};
    constexpr unsigned classes[] = {0, 1, 2, 2, 0, 1};
    if (id < 0 || id >= 6) return {};
    const auto restriction = id == 0 ? Vehicles::karts : id == 1 ? Vehicles::bikes : Vehicles::both;
    return {id, retro ? rewind[id] : standard[id], restriction, classes[id], classes[id], id == 3};
}

struct RaceSettings {
    Vehicles vehicles = Vehicles::both;
    unsigned engineClass = 1, cpuMode = 1;
    std::uint32_t flags{};

    constexpr void apply(Choice selected) {
        if (selected.id < 0) return;
        vehicles = selected.vehicles;
        engineClass = selected.engineClass;
        cpuMode = selected.cpuMode;
        flags = (flags & ~1u) | unsigned(selected.mirror);
    }
};

struct Target {
    int page = -1, section = -1;
    unsigned delay{};
    bool backward{};
    Choice choice{};
};

// The last moving control is still one layout update behind when the first
// direction is accepted. Its horizontal displacement can change a wrap target.
constexpr Rect pane(int count, int i, bool firstActive, bool backwards) {
    constexpr float root = 1.000000119f;
    float x = -.730774224f;
    if (firstActive && i == (backwards ? 0 : count - 1)) x = backwards ? -61.5307617f : 60.0692139f;
    const float y = (count == 3 ? 108 - 95 * i : 118 - 75 * i) * root;
    return {x, y, 170.269257f, (y + 36.f * root) - y};
}

inline std::uint32_t score(Rect from, Rect to, Direction d) {
    if (!d.y) return license::unreachable;
    const auto direct = license::distance(from, to, d);
    if (direct != license::unreachable) return direct;
    const float dx = to.x - from.x, dy = to.y - from.y;
    if (!d.x) return static_cast<std::uint32_t>(456.f + d.y * dy + dx * dx);
    const float x = d.x * from.halfWidth, y = d.y * from.halfHeight;
    const float inverse = 1.f / std::sqrt(x * x + y * y);
    return 0x80000000u + int((x * inverse) * dx + (y * inverse) * dy);
}

inline int navigate(int count, int from, Direction d, bool firstActive = false, bool backwards = false) {
    if (!d.y || from < 0 || from >= count) return from;
    if (!firstActive) return (from - d.y + count) % count;
    const Rect origin = pane(count, from, true, backwards);
    int next = from;
    auto best = license::unreachable;
    for (int i = 0; i < count; ++i) {
        if (i == from) continue;
        const auto value = score(origin, pane(count, i, true, backwards), d);
        // Buttons are in top-to-bottom order. A tie within two points goes up.
        if (best == license::unreachable || value + 2 < best) {
            best = value;
            next = i;
        }
    }
    return next;
}

struct Flow {
    bool retro{};
    Unlocks unlocks{};
    int button{}, previous = -1, footerButton{};
    unsigned frame{}, elapsed{};
    Phase phase = Phase::entering;
    Target target{};
    RaceSettings race{};
    bool pending{}, reverse{}, mixed{};
    license::Buttons buttons{};
    std::array<license::Hover, 4> hover{};

    explicit constexpr Flow(bool isRetro = false) : Flow(isRetro, {}) {}
    constexpr Flow(bool isRetro, Unlocks flags) : retro(isRetro), unlocks(isRetro ? Unlocks{true, true, true} : flags) {
        enter();
    }

    constexpr int count() const { return unlocks.fourth ? 4 : 3; }
    constexpr unsigned duration() const { return unlocks.fourth ? 15 : 13; }
    constexpr bool showSwitch() const { return unlocks.mixed50 || unlocks.mixed100; }
    constexpr bool ready() const { return phase == Phase::active && !pending; }
    constexpr bool finished() const { return phase == Phase::finished; }

    constexpr int choiceId(int index) const {
        if (index < 0 || index >= count()) return -1;
        if (retro) {
            const int id = count() - 1 - index;
            return id < 2 ? id + 4 : id;
        }
        if (mixed && ((index == 0 && unlocks.mixed50) || (index == 1 && unlocks.mixed100))) return index + 4;
        return index;
    }
    constexpr int choiceId() const { return choiceId(button); }
    constexpr Choice selected() const { return choice(retro, choiceId()); }
    constexpr unsigned message() const { return choice(retro, choiceId(footerButton)).message(); }
    constexpr std::array<int, 4> choices() const { return {choiceId(0), choiceId(1), choiceId(2), choiceId(3)}; }

    // Forward entry selects the first row. Returning from character selection
    // preserves the highlighted row and the PAL vehicle toggle.
    constexpr void enter(int remembered = -1, bool backwards = false) {
        const int oldButton = button;
        if (remembered < 0) remembered = button;
        button = backwards && remembered >= 0 && remembered < count() ? remembered : 0;
        // Retro relabels every row before clearing the old selection. The
        // old row can supply the last help message until focus changes.
        footerButton = retro && !backwards && oldButton < count() ? oldButton : button;
        previous = -1;
        frame = elapsed = 0;
        phase = Phase::entering;
        target = {};
        race.flags &= ~1u;
        if (!backwards) race.vehicles = Vehicles::both;
        pending = false;
        reverse = backwards;
        buttons = {};
        plusLocked = true;
        hover = {};
        hover[button].state = license::Hover::State::selected;
        animate();
    }

    constexpr float position(unsigned control) const {
        if (control >= unsigned(count() + 4) || phase == Phase::active || finished()) return 0.f;
        const int start = control > 0 && control < unsigned(count()) ? int(2 * control - 1) : 0;
        const int offset = reverse ? int(duration()) - 10 - start : start;
        const int delay = phase == Phase::leaving ? int(target.delay) : 0;
        const int local = int(frame) - offset - delay;
        const float distance = local <= 0 ? 0.f : local >= 10 ? 1.f : .1f * local;
        const float result = phase == Phase::entering ? distance - 1.f : distance;
        return reverse && result != 0.f ? -result : result;
    }

    // enter() represents tick zero. A fresh Start or Plus edge requests the
    // vehicle switch. Retro's callback re-applies its fixed set of mixed rows.
    Action step(Input input, bool plus = false) {
        if (finished()) return Action::none;
        ++elapsed;
        if (phase == Phase::entering && elapsed == duration() + 1) {
            phase = Phase::active;
            frame = 0;
        } else if (phase == Phase::active && pending) {
            phase = Phase::leaving;
            frame = 0;
            pending = false;
        } else if (phase == Phase::leaving && frame == duration() + target.delay) {
            phase = Phase::finished;
            return Action::none;
        } else {
            ++frame;
        }
        const Action action = ready() ? handle(input, plus) : Action::none;
        animate();
        return action;
    }

private:
    bool plusLocked = true;

    constexpr void animate() {
        for (int i = 0; i < count(); ++i) hover[i].advance(i == button, 6.f, 100.f, 92.f);
    }

    Action handle(Input input, bool plus) {
        const auto edges = buttons.poll(input);
        const bool change = plus && !plusLocked;
        plusLocked = plus;
        const auto next = navigate(count(), button, edges.move, frame == 0, reverse);
        if (next != button) {
            previous = button;
            footerButton = button = next;
            buttons.lock();
            plusLocked = true;
            return Action::focus;
        }
        if (edges.confirm) {
            target = {characterPage, -1, 31, false, selected()};
            race.apply(target.choice);
            pending = true;
            reverse = false;
            return Action::choose;
        }
        if (edges.back) {
            target = {singlePage, -1, 0, true};
            pending = reverse = true;
            return Action::back;
        }
        if (change && (retro || showSwitch())) {
            if (!retro) mixed = !mixed;
            footerButton = button;
            return Action::change;
        }
        return Action::none;
    }
};

}  // namespace port::engine
