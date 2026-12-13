#include "mod_settings.hpp"

#include <chrono>

namespace port::mod_settings {
namespace {
using license::Rect;

constexpr unsigned duration(Page page) { return page == Page::detail ? 20 : 10; }

constexpr Rect pane(Page page, unsigned i, bool selected, bool first) {
    constexpr float root = 1.000000119f;
    const float slide = first ? 608.f * (1.f - 9.f * .1f) : 0;
    auto button = [&](float x, float y) {
        const float scale = selected ? 1.f : .9f;
        return Rect{(x + slide) * root, y * root, 80.106926f * scale, 25.2f * scale};
    };
    if (page == Page::grid) return button(155.f * (int(i % 3) - 1), 130.f - 52.f * (i / 3));
    if (page == Page::detail) {
        if (i < 3) return button(i == 0 ? 0.f : i == 1 ? -155.f : 155.f, -135);
        if (i < 11)
            return {-10.f, (i < 9 ? 140.f - 30.f * (i - 3) : -100.f + 30.f * (i - 9)) * root, 288.000031f, 15.1875f};
    }
    if (page == Page::items) {
        // Map gameplay item indices to cells in the seven-column grid.
        constexpr unsigned position[]{0, 2, 4, 6, 7, 8, 15, 16, 19, 11, 9, 10, 17, 18, 13, 12, 1, 3, 5};
        if (i < 19) {
            const auto cell = position[i];
            return {((float(cell % 7) - 3) * 76.f + 1.05f + slide) * root, (132.35f - 95.f * (cell / 7)) * root,
                    36.3825f, 32.6025f};
        }
        if (i < 22) return button(200.f * (int(i) - 20), -130);
    }
    return {-213.307724f, -185.000015f, 51.6288605f, 19.3500061f};
}
}  // namespace

void Flow::enter(Origin source, bool newSection) {
    if (newSection || origin != source) visitedGrid = visitedDetail = false;
    origin = source;
    fastNavigation = settings.radio[1][0];
    category = 0;
    page = Page::finished;
    activate(Page::grid);
}

void Flow::activate(Page next) {
    page = next;
    phase = page == Page::finished ? Phase::finished : Phase::entering;
    elapsed = frame = tab = 0;
    delay = (visitedGrid && page == Page::grid) || (visitedDetail && page == Page::detail) ? 31 : 0;
    if (page == Page::grid) visitedGrid = true;
    if (page == Page::detail) visitedDetail = true;
    selectorReady = {};
    focus = page == Page::grid ? 14 : 0;
    cursor = -1;
    pending = fast() && !finished();
    reverse = refocus = backPressed = changed = chosen = false;
    target = Page::finished;
    buttons = {};
    horizontal = 0;
    repeatAge = 0;
}

Action Flow::leave(Page next, Action action) {
    // Fast navigation takes effect when leaving the menu preferences page.
    if (page == Page::detail && category == 1) fastNavigation = settings.radio[1][0];
    target = next;
    pending = true;
    backPressed = action == Action::back;
    reverse = page == Page::grid && backPressed;
    delay = page == Page::items ? 0 : 31;
    return action;
}

unsigned Flow::navigate(Direction direction) const {
    if (!direction) return focus;
    const unsigned count = page == Page::grid ? gridCount() : page == Page::items ? 23 : 12;
    const bool sliding = frame == 0 && !fast();
    const auto from = pane(page, focus, true, sliding);
    auto score = license::unreachable;
    unsigned best = focus;
    for (unsigned i = 0; i < count; ++i) {
        if (i == focus) continue;
        if (page == Page::detail) {
            if ((i == 1 || i == 2) && tabCount() == 1) continue;
            if (i >= 3 && i <= 8 && i - 3 >= radioCount()) continue;
            if (i >= 9 && i <= 10 && i - 9 >= selectorCount()) continue;
        }
        auto distance = license::distance(from, pane(page, i, false, sliding), direction);
        if (distance < score) {
            best = i;
            score = distance;
        }
    }
    return best;
}

Action Flow::updateGrid(license::Edges edges) {
    if (edges.confirm) {
        // Region opens an online section from Single Player. Leave that control inert offline.
        if (focus >= categories.size()) return Action::blocked;
        category = focus;
        return leave(focus == 9 ? Page::items : Page::detail, Action::select);
    }
    if (edges.back) return leave(Page::finished, Action::back);
    return Action::none;
}

Action Flow::updateDetail(license::Edges edges) {
    if (focus >= 3 && focus < 9) {
        const auto field = radio(focus - 3);
        if (edges.move.x) {
            cursor = (cursor + int(field.count) + edges.move.x) % int(field.count);
            return Action::focus;
        }
        if (edges.confirm) {
            auto value = std::uint8_t(cursor);
            settings.radio[category][tab * 6 + focus - 3] = value;
            // Race and Royale share this field.
            if (field.id == 0x6a005) settings.radio[0][15] = settings.radio[6][1] = value;
            return Action::change;
        }
    } else if (focus == 9 || focus == 10) {
        if (elapsed < selectorReady[focus - 9] && (edges.move.x || edges.confirm)) return Action::none;
        if (edges.confirm) {
            refocus = true;
            return Action::select;
        }
        if (edges.move.x) {
            // The rolling label accepts another change once its animation completes.
            selectorReady[focus - 9] = elapsed + 12;
            const auto field = selector(focus - 9);
            auto& value = settings.selector[category][tab * 2 + focus - 9];
            value = std::uint8_t((value + int(field.count) + edges.move.x) % int(field.count));
            return Action::change;
        }
    } else if (edges.confirm) {
        if (focus == 0) return leave(Page::grid, Action::save);
        // Tab switches update the content immediately. Save takes focus on the next tick.
        tab = (tab + (focus == 1 ? tabCount() - 1 : 1)) % tabCount();
        refocus = true;
        return Action::tab;
    }
    if (edges.back) return leave(Page::grid, Action::back);
    return Action::none;
}

Action Flow::updateItems(license::Edges edges) {
    if (edges.confirm) {
        // Confirm on the Back pane flashes the button without leaving Items.
        chosen = true;
        if (focus < 19)
            settings.items ^= 1u << focus;
        else if (focus == 19)
            settings.items = 0x7ffff;
        else if (focus == 20)
            settings.items = 0;
        else if (focus == 21) {
            if (!randomSeed) randomSeed = std::uint32_t(std::chrono::steady_clock::now().time_since_epoch().count());
            randomSeed = randomSeed * 1103515245u + 12345u;
            settings.items = randomSeed >> 13;
        } else
            return Action::none;
        return Action::change;
    }
    if (edges.back) return leave(Page::grid, Action::back);
    return Action::none;
}

Action Flow::step(Input input) {
    chosen = false;
    const auto action = update(input);
    changed = action == Action::change;
    return action;
}

Action Flow::update(Input input) {
    if (finished()) return Action::none;
    ++elapsed;
    if (pending) {
        pending = false;
        frame = 0;
        if (phase == Phase::leaving) {
            activate(target);
            return Action::page;
        }
        phase = phase == Phase::entering ? Phase::active : Phase::leaving;
    } else
        ++frame;
    if (phase != Phase::active) {
        pending = fast() || frame == duration(page) + (phase == Phase::leaving ? delay : 0);
        return Action::none;
    }
    auto edges = buttons.poll(input);
    // Option rows repeat horizontal inputs separately from page navigation.
    auto x = buttons.held.x;
    repeatAge = x && x == horizontal ? repeatAge + 1 : 0;
    horizontal = x;
    if (refocus) {
        focus = 0;
        refocus = false;
        buttons.lock();
        return Action::focus;
    }
    if (page == Page::detail && focus >= 3 && focus <= 10 && x) {
        edges.move = {repeatAge % 15 == 0 && !edges.confirm && !edges.back ? x : 0, 0};
        return updateDetail(edges);
    }
    if (page == Page::grid && frame == 0) {
        focus = 0;
        buttons.lock();
    }
    const unsigned next = navigate(edges.move);
    if (next != focus) {
        focus = next;
        cursor = page == Page::detail && focus >= 3 && focus < 9 ? int(radio(focus - 3).value) : -1;
        buttons.lock();
        return Action::focus;
    }
    if (page == Page::grid) return updateGrid(edges);
    if (page == Page::detail) return updateDetail(edges);
    return updateItems(edges);
}
}  // namespace port::mod_settings
