#pragma once

#include <array>
#include <cstdint>

#include "navigation.hpp"

namespace port::license {

enum class Slot { empty, ready, missingMii };
enum class Page : int { none = -1, notice = 0x4d, confirm = 0x52, title = 0x57, menu = 0x5a, select = 0x65 };
enum class Phase { entering, active, leaving, finished };
enum class Prompt { none, create, change };
enum class Action { none, focus, titleConfirm, select, settings, back, accept, cancel, notice };

constexpr unsigned heading(bool retro) { return retro ? 0x2849 : 0x838; }
constexpr Focus defaultFocus(int section, unsigned previous) {
    if (section == 0x43) return Focus::settings;
    return previous < 4 ? static_cast<Focus>(previous) : Focus::first;
}
constexpr Focus activate(Focus previous, bool reverse) { return reverse ? previous : Focus::first; }

struct Messages {
    unsigned title{}, window{};
};

constexpr Messages messages(Prompt prompt) {
    if (prompt == Prompt::create) return {0x836, 0x835};
    if (prompt == Prompt::change) return {0x898, 0x89d};
    return {};
}

struct Loadout {
    int driver = 0, vehicle = -1;
    constexpr bool operator==(const Loadout&) const = default;
};

struct Usage {
    std::array<std::uint16_t, 25> drivers{};
    std::array<std::uint16_t, 36> vehicles{};

    static constexpr int favorite(const auto& counts) {
        int result = -1;
        std::uint16_t best{};
        for (unsigned i = 0; i < counts.size(); ++i) {
            if (counts[i] <= best) continue;
            best = counts[i];
            result = static_cast<int>(i);
        }
        return result;
    }

    // Retro keeps the most used vehicle, adjusting the driver when the two
    // favorites are incompatible. Ties go to the lowest index.
    constexpr Loadout defaults(bool retro) const {
        if (!retro) return {};
        const int vehicle = favorite(vehicles);
        if (vehicle < 0) return {};
        const int driver = favorite(drivers);
        constexpr int weight[]{1, 0, 2, 2, 0, 0, 0, 1, 0, 2, 1, 2, 0, 0, 0, 1, 1, 1, 1, 2, 1, 2, 2, 2, 0};
        constexpr int fallback[]{4, 15, 22};
        const int size = vehicle % 3;
        return {driver >= 0 && weight[driver] == size ? driver : fallback[size], vehicle};
    }
};

struct History {
    std::array<std::uint8_t, 4> date{};
    std::array<std::uint8_t, 3> daily{};

    constexpr void update(std::array<std::uint8_t, 4> today) {
        if (date[0] == today[0] && date[1] == today[1] && date[2] == today[2]) return;
        date = today;
        daily = {0, daily[0], daily[1]};
    }
};

// The save layer supplies the first pending item in each unlock list,
// or -1 when none remains. The first list takes precedence.
constexpr int rewardSection(int first, int second) {
    if (first >= 0 && first < 61) {
        if (first < 17) return 0x93;
        if (first < 32) return 0x90;
        if (first < 35) return 0x92;
        return first < 37 ? 0x90 : 0x91;
    }
    if (second < 0) return -1;
    if (second < 12) return 0x90;
    if (second < 14) return 0x92;
    if (second >= 34 && second < 52) return 0x91;
    return second == 52 ? 0x93 : -1;
}

struct Target {
    Page page = Page::none;
    int section = -1;
    bool reverse{};
    unsigned delay{};
    Prompt prompt = Prompt::none;
};

constexpr Target choose(Slot slot, int reward = -1, unsigned delay = 21) {
    if (slot == Slot::empty) return {Page::confirm, -1, false, delay, Prompt::create};
    if (slot == Slot::missingMii) return {Page::confirm, -1, false, delay, Prompt::change};
    return {reward == -1 ? Page::menu : Page::none, reward, false, delay};
}

constexpr Target answer(Prompt prompt, bool yes, unsigned delay = 31) {
    if (!yes) return {Page::select, -1, true};
    return {Page::none, prompt == Prompt::create ? 0x45 : 0x46, false, delay};
}

constexpr Target settings(bool blocked, unsigned delay = 31) {
    return blocked ? Target{Page::notice} : Target{Page::none, 0x8c, false, delay};
}

constexpr Target back(unsigned delay = 0) { return {Page::title, -1, true, delay}; }

struct Motion {
    unsigned controls{}, stagger{};
    std::array<unsigned, 7> start{};
};

// Each control travels for ten ticks, with per-page delays in control order.
constexpr Motion motion(Page page) {
    switch (page) {
        case Page::title:
            return {2, 0};
        case Page::select:
            return {7, 2, {0, 0, 0, 2, 2, 1, 0}};
        case Page::confirm:
            return {4, 3, {0, 3, 0, 0}};
        case Page::menu:
            return {7, 3, {3, 0, 0, 2, 0, 0, 0}};
        default:
            return {};
    }
}

constexpr unsigned duration(Page page) {
    const auto timing = motion(page);
    return timing.controls ? 10 + timing.stagger : 0;
}

// Logical update time, before the display queue. A request is visible to
// callbacks on its input tick. The first leaving frame is the following tick.
struct Flow {
    std::array<Slot, 4> slots{};
    int reward = -1;
    bool settingsBlocked{};
    Page page = Page::title;
    Phase phase = Phase::active;
    unsigned frame{}, elapsed{};
    Focus focus = Focus::first;
    bool reverse{}, pending{};
    Prompt prompt = Prompt::none;
    Target target{};
    bool notice{};
    Buttons buttons{};
    Cards cards{};

    constexpr bool ready() const { return phase == Phase::active && !pending && !notice; }
    constexpr bool finished() const { return phase == Phase::finished; }

    constexpr void fromTitle() {
        page = Page::title;
        phase = Phase::active;
        request({Page::select});
    }

    constexpr void request(Target next) {
        target = next;
        pending = true;
        reverse = next.reverse;
    }

    constexpr void enter(Page next, bool backwards = false) {
        page = next;
        reverse = backwards;
        pending = false;
        notice = false;
        latched = false;
        frame = elapsed = 0;
        prompt = next == Page::confirm ? target.prompt : Prompt::none;
        target = {};
        if (next == Page::select) {
            focus = activate(focus, backwards);
            cards.reset(focus);
        }
        phase = next == Page::none ? Phase::finished : Phase::entering;
        buttons = {};
    }

    constexpr float position(unsigned control) const {
        const auto timing = motion(page);
        if (control >= timing.start.size() || control >= timing.controls) return 0.f;
        if (phase == Phase::active || finished()) return 0.f;
        const unsigned start = timing.start[control];
        const unsigned offset = reverse ? timing.stagger - start : start;
        const unsigned delay = phase == Phase::leaving ? target.delay : 0;
        const int local = int(frame) - int(offset) - int(delay);
        const float distance = local <= 0 ? 0.f : local >= 10 ? 1.f : .1f * local;
        const float result = phase == Phase::entering ? distance - 1.f : distance;
        return reverse && result != 0.f ? -result : result;
    }

    Action step(Input input, const Bounds* hitPanes = nullptr) {
        if (finished() || notice) return Action::none;
        ++elapsed;
        if (pending && phase == Phase::active) {
            pending = false;
            phase = Phase::leaving;
            frame = 0;
        } else if (phase == Phase::leaving && pending) {
            pending = false;
            if (target.page == Page::none) {
                phase = Phase::finished;
                return Action::none;
            }
            enter(target.page, target.reverse);
        } else if (phase == Phase::entering && pending) {
            pending = false;
            phase = Phase::active;
            frame = 0;
            buttons = {};
        } else {
            ++frame;
        }
        if (phase == Phase::entering) pending = frame == duration(page);
        if (phase == Phase::leaving) pending = frame == duration(page) + target.delay;
        const bool titleEdge = input.confirm && !previousConfirm;
        previousConfirm = input.confirm;
        if (page == Page::select && phase != Phase::active) cards.advance(focus);
        if (phase == Phase::leaving) return Action::none;
        if (page == Page::title) {
            if (elapsed && titleEdge) latched = true;
            if (!latched || phase != Phase::active) return Action::none;
            fromTitle();
            return Action::titleConfirm;
        }
        if (phase != Phase::active) return Action::none;
        auto edges = buttons.poll(input);
        if (page == Page::select) {
            if (edges.move) {
                const auto next =
                    navigate(focus, edges.move, hitPanes ? *hitPanes : cards.hitPanes(frame == 0, reverse));
                if (next != focus) {
                    focus = next;
                    cards.advance(focus);
                    buttons.lock();
                    return Action::focus;
                }
            }
            cards.advance(focus);
            if (edges.confirm) {
                if (focus == Focus::settings) {
                    if (settingsBlocked) {
                        notice = true;
                        return Action::notice;
                    }
                    request(settings(false));
                    return Action::settings;
                }
                request(choose(slots[static_cast<unsigned>(focus)], reward));
                return Action::select;
            }
            if (edges.back) {
                request(back());
                return Action::back;
            }
        } else if (page == Page::confirm && (edges.confirm || edges.back)) {
            request(answer(prompt, edges.confirm));
            return edges.confirm ? Action::accept : Action::cancel;
        } else if (page == Page::menu && edges.back) {
            request({Page::select, -1, true});
            return Action::back;
        }
        return Action::none;
    }

private:
    bool previousConfirm{}, latched{};
};

}  // namespace port::license
