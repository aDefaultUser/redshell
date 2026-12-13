#pragma once

#include "license.hpp"

#include <algorithm>
#include <array>

namespace port::create {

using license::Input;
using license::Phase;

enum class Page { loading, pick, confirm, saved, notice, menu, licenses };
enum class Action { none, page, focus, tab, select, back, confirm, created, dismiss };

inline constexpr unsigned consoleTab = 6, guestTab = 7;

constexpr unsigned exitFade(unsigned age) { return 255 * std::min(age, 20u) / 20; }
constexpr unsigned entryFade(unsigned age) { return 255 - exitFade(age); }

constexpr unsigned duration(Page page) {
    switch (page) {
        case Page::pick: return 15;
        case Page::confirm:
        case Page::saved: return 13;
        case Page::notice: return 10;
        default: return 0;
    }
}

// Widescreen hit panes. Console profiles are absent in the offline profile set.
inline constexpr std::array<license::Rect, 8> panes{{
    {-180.000015f, 40.0000038f, 24.1701965f, 33.0750084f},
    {-90.0000076f, 40.0000038f, 24.1701889f, 33.0750084f},
    {0.f, 40.0000038f, 24.1701927f, 33.0750084f},
    {90.0000076f, 40.0000038f, 24.1701889f, 33.0750084f},
    {180.000015f, 40.0000038f, 24.1701965f, 33.0750084f},
    {-180.000015f, -50.0000076f, 24.1701965f, 33.0750046f},
    {-180.000015f, 134.000015f, 61.0314178f, 23.6666565f},
    {0.f, 134.000015f, 61.031414f, 23.6666565f},
}};

inline unsigned navigate(unsigned focus, unsigned tab, license::Direction direction) {
    if (focus >= panes.size() || !direction) return focus;
    unsigned chosen = focus;
    auto best = license::unreachable;
    for (unsigned i = tab == 0 ? consoleTab : 0; i < panes.size(); ++i) {
        if (i == focus) continue;
        const auto score = license::distance(panes[focus], panes[i], direction);
        if (score < best) {
            best = score;
            chosen = i;
        }
    }
    return chosen;
}

struct Flow {
    Page page = Page::loading;
    Phase phase = Phase::entering;
    unsigned slot{}, focus{}, guest{}, tab = 1;
    unsigned creationAge{}, elapsed{}, frame{}, delay{}, fade{};
    bool created{}, pending{}, reverse{};

    // Start on the tick that accepted the empty-slot prompt.
    constexpr void begin(unsigned selectedSlot) {
        *this = {};
        slot = selectedSlot;
    }

    constexpr bool finished() const { return page == Page::menu || page == Page::licenses; }

    // On first entry the section unlocks input six ticks after the page activates.
    constexpr bool ready() const {
        return phase == Phase::active && !pending && (page != Page::pick || reverse || elapsed >= 22);
    }

    Action step(Input input) {
        if (finished()) return Action::none;
        ++creationAge;
        ++elapsed;
        if (changingSection) {
            ++sectionAge;
            // Only the original prompt has a click animation before the section fade.
            const unsigned hold = next == Page::pick ? 31 : 0;
            fade = sectionAge <= hold ? 0 : exitFade(sectionAge - hold);
            if (sectionAge == hold + 27) {
                changingSection = false;
                return enter(next);
            }
        } else if (page == Page::pick && !reverse) {
            fade = entryFade(elapsed);
        }
        if (page == Page::loading) return Action::none;

        if (pending) {
            pending = false;
            frame = 0;
            if (phase == Phase::leaving) {
                if (!changingSection) return enter(next);
                page = Page::loading;
                elapsed = 0;
                return Action::page;
            }
            phase = phase == Phase::entering ? Phase::active : Phase::leaving;
        } else {
            ++frame;
        }
        if (phase != Phase::active) {
            pending = frame == duration(page) + (phase == Phase::leaving ? delay : 0);
            return Action::none;
        }
        if (!ready()) return Action::none;
        if (focusFirstGuest) {
            focusFirstGuest = false;
            focus = 0;
            buttons.lock();
            return Action::focus;
        }

        const auto edges = buttons.poll(input);
        switch (page) {
            case Page::pick: {
                const unsigned moved = navigate(focus, tab, edges.move);
                if (moved != focus) {
                    focus = moved;
                    buttons.lock();
                    return Action::focus;
                }
                if (edges.confirm && focus < consoleTab) {
                    guest = focus;
                    request(Page::confirm);
                    return Action::select;
                }
                if (edges.confirm) {
                    // Every tab click flashes. Only switching lists resets guest focus.
                    if (focus != tab + consoleTab) {
                        tab = focus - consoleTab;
                        focusFirstGuest = tab == 1;
                    }
                    return Action::tab;
                }
                if (edges.back) {
                    request(Page::licenses);
                    return Action::back;
                }
                break;
            }
            case Page::confirm:
                if (edges.confirm) {
                    request(Page::saved);
                    return Action::confirm;
                }
                if (edges.back) {
                    request(Page::pick);
                    return Action::back;
                }
                break;
            case Page::saved:
            case Page::notice:
                if (edges.confirm) {
                    request(page == Page::saved ? Page::notice : Page::menu);
                    return Action::dismiss;
                }
                break;
            default: break;
        }
        return Action::none;
    }

private:
    license::Buttons buttons{};
    Page next = Page::pick;
    unsigned sectionAge{};
    bool changingSection = true, focusFirstGuest{};

    constexpr void request(Page destination) {
        next = destination;
        pending = true;
        reverse = next == Page::pick || next == Page::licenses;
        delay = next == Page::confirm || next == Page::saved ? 31 : 0;
        changingSection = next == Page::licenses || next == Page::menu;
        sectionAge = 0;
    }

    constexpr Action enter(Page destination) {
        page = destination;
        elapsed = frame = 0;
        pending = false;
        phase = finished() ? Phase::finished : Phase::entering;
        buttons = {};
        // Returning to the existing picker retains its previous departure delay.
        delay = page == Page::pick && reverse ? 31 : 0;
        if (page == Page::saved) {
            created = true;
            return Action::created;
        }
        return Action::page;
    }
};

}  // namespace port::create
