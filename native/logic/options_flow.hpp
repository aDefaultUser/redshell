#pragma once

#include <algorithm>

#include "license.hpp"

namespace port::options {
using license::Input;
using license::Phase;
enum class Menu { options, license };
enum class Page { loading, options, license, licenses, menu, handoff };
enum class Action { none, page, focus, select, back, blocked };

struct Target {
    int page = -1;
    int section = -1;
    unsigned delay{};
    bool reverse{};
};

constexpr unsigned rowCount(Menu menu, bool retro) { return menu == Menu::options && retro ? 4u : 3u; }

constexpr Target choose(Menu menu, bool retro, unsigned row) {
    if (menu == Menu::options) {
        if (row == 0) return {0xc6, -1, 31};  // Rumble, with its 0xc3 dialog.
        if (retro && row == 3) return {0x108, -1, 31};
    } else {
        if (row == 0) return {0xce, -1, 31};  // Records
        if (row == 1) return {0x60, -1, 31};  // Change Mii
    }
    // Online, channel installation and erasure stay inactive in the offline flow.
    return {};
}

constexpr Target back(Menu menu) {
    return menu == Menu::options ? Target{0x65, 0x43, 0, true} : Target{0x5a, 0x41, 0, true};
}

constexpr unsigned loadTime(Menu menu) { return menu == Menu::options ? 58 : 27; }
constexpr unsigned duration(Menu menu) { return menu == Menu::options ? 13 : 15; }
constexpr unsigned exitFade(unsigned age) { return 255 * std::min(age, 20u) / 20; }

struct Flow {
    bool retro{};
    Menu menu = Menu::options;
    Page page = Page::loading;
    Phase phase = Phase::entering;
    unsigned age{}, elapsed{}, frame{}, focus{}, fade{};
    int previous = -1;
    Target target{};
    bool pending{}, reverse{};
    license::Buttons buttons{};

    explicit constexpr Flow(bool isRetro = false) : retro(isRetro) {}

    // Begin on the logical tick that accepted the originating menu button.
    constexpr void begin(Menu next) {
        *this = Flow(retro);
        menu = next;
    }

    constexpr void enter(Menu next) {
        begin(next);
        age = loadTime(menu);
        page = menu == Menu::options ? Page::options : Page::license;
        fade = 255;
    }

    // A submenu return keeps the section and restores its highlighted row.
    constexpr void resume(unsigned sectionTick, unsigned row = 3, bool fast = false) {
        enter(Menu::options);
        age += sectionTick;
        pending = fastNavigation = fast && retro;
        focus = std::min(row, rowCount(menu, retro) - 1);
        fade = 0;
        returning = true;
        reverse = true;
        target.delay = 31;
    }

    constexpr bool finished() const { return phase == Phase::finished; }
    constexpr bool ready() const { return phase == Phase::active && !pending && (returning || elapsed >= 22); }
    constexpr unsigned sectionAge() const { return age - std::min(age, loadTime(menu)); }

    constexpr Action step(Input input) {
        if (finished()) return Action::none;
        ++age;
        if (age <= loadTime(menu)) {
            const auto hold = loadTime(menu) - 27;
            fade = age <= hold ? 0 : exitFade(age - hold);
            if (age < loadTime(menu)) return Action::none;
            enter(menu);
            return Action::page;
        }
        ++elapsed;
        if (reverse && !returning) {
            // Back fades the section independently of the page's exit slide.
            fade = exitFade(++exitAge);
            if (exitAge == 27) {
                phase = Phase::finished;
                page = menu == Menu::options ? Page::licenses : Page::menu;
                return Action::page;
            }
        } else {
            fade = 255 - exitFade(sectionAge());
        }
        if (page == Page::loading) return Action::none;

        if (pending) {
            pending = false;
            frame = 0;
            if (phase == Phase::leaving) {
                elapsed = 0;
                if (reverse) {
                    page = Page::loading;
                } else {
                    page = Page::handoff;
                    phase = Phase::finished;
                }
                return Action::page;
            }
            phase = phase == Phase::entering ? Phase::active : Phase::leaving;
        } else {
            ++frame;
        }
        if (phase != Phase::active) {
            pending = fastNavigation || frame == duration(menu) + (phase == Phase::leaving ? target.delay : 0);
            return Action::none;
        }
        if (!ready()) return Action::none;
        const auto edges = buttons.poll(input);
        if (edges.move.y) {
            previous = int(focus);
            const unsigned count = rowCount(menu, retro);
            // On the first reverse tick the first row is still sliding in.
            if (returning && !fastNavigation && frame == 0 && focus == 3 && edges.move.y < 0 && edges.move.x <= 0)
                focus = 1;
            else
                focus = (focus + count - edges.move.y) % count;
            buttons.lock();
            return Action::focus;
        }
        if (edges.confirm) {
            auto next = choose(menu, retro, focus);
            if (next.page < 0) return Action::blocked;
            target = next;
            reverse = returning = false;
            pending = true;
            return Action::select;
        }
        if (edges.back) {
            returning = false;
            target = back(menu);
            pending = reverse = true;
            return Action::back;
        }
        return Action::none;
    }

private:
    bool returning{}, fastNavigation{};
    unsigned exitAge{};
};

}  // namespace port::options
