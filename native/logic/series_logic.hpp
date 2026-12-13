#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "engine_logic.hpp"
#include "navigation.hpp"

// Local VS rules, and the pages VS and Battle share: the select page (two games and Rules), the
// rules page and Check Teams. Times are logical ticks measured on the supplied PAL and Retro Rewind
// menus (drive-5 versus and battle observations); the course and stage choice reuse the cup page
// and the Time Trial course flow (trial_logic.hpp).
namespace port::series {

using license::Input;

// Course or stage order, in display order.
enum class Order { choose, random, inOrder };

struct ClassOption {
    unsigned cc{}, engineClass{};
    bool mirror{};  // Retro Rewind runs 100cc through the mirror flag (race/engine_class.hpp).
    bool custom{};  // Retro Rewind's Custom, which keeps the 100cc pathway
};

// Class options in display order. Retro Rewind's own custom speed setting is not ported.
inline constexpr std::array<ClassOption, 3> palClasses{{{50, 0, false, false}, {100, 1, false, false},
                                                        {150, 2, false, false}}};
inline constexpr std::array<ClassOption, 4> retroClasses{
    {{500, 0, false, false}, {200, 1, false, false}, {150, 2, false, false}, {100, 2, true, true}}};
inline constexpr std::array<unsigned, 9> raceCounts{2, 3, 4, 5, 8, 10, 12, 16, 32};
inline constexpr unsigned cpuLevels = 3;  // Easy, Normal and Hard
// Recommended (Retro Rewind Balanced), Frantic (Aggressive), Basic (Strategic) and None.
inline constexpr unsigned itemSettings = 4;
// Vehicle options in display order: All, Karts, Bikes.
inline constexpr std::array<engine::Vehicles, 3> vehicleOptions{engine::Vehicles::both, engine::Vehicles::karts,
                                                                engine::Vehicles::bikes};

constexpr unsigned classCount(bool retro) { return retro ? unsigned(retroClasses.size()) : unsigned(palClasses.size()); }
constexpr ClassOption classOption(bool retro, unsigned index) {
    return retro ? retroClasses.at(index) : palClasses.at(index);
}

struct Rules {
    bool teams{};  // the select page's Team button, not a rules row
    unsigned races = 4;
    unsigned engineClass{};  // Index into the edition's class options
    unsigned cpu = 1;        // CPU skill, 0 to 2
    engine::Vehicles vehicles = engine::Vehicles::both;
    Order order = Order::choose;
    unsigned items{};  // Index into the item options
    constexpr bool operator==(const Rules&) const = default;
};

// 150cc, the third class option, on both editions.
constexpr Rules defaults(bool) { return {.engineClass = 2}; }

enum class Row { engineClass, cpu, vehicles, order, items, races, ok };
enum class Action { none, focus, change, select, next, accept, back };

// Inputs count from this page age. A select page confirm opens the next page 45 ticks later, OK
// on the rules returns to the select page after 53, and Check Teams opens the vehicles 52 ticks
// after its confirm. Back leaves after the same times (not measured).
inline constexpr int inputAge = 12, selectLeave = 45, rulesLeave = 53, teamsLeave = 52;

// PAL Team VS and both editions' battles show Check Teams after the driver. Retro Rewind's Team
// VS skips it.
constexpr bool checkTeams(bool retro, bool battle, bool teams) { return battle || (teams && !retro); }

namespace detail {
constexpr unsigned cycle(unsigned value, unsigned count, int step) { return (value + count + unsigned(step)) % count; }

template <std::size_t N>
constexpr unsigned indexOf(const std::array<unsigned, N>& values, unsigned value) {
    for (unsigned i = 0; i < N; ++i)
        if (values[i] == value) return i;
    return 0;
}

constexpr unsigned vehicleIndex(engine::Vehicles vehicles) {
    for (unsigned i = 0; i < vehicleOptions.size(); ++i)
        if (vehicleOptions[i] == vehicles) return i;
    return 0;
}

template <std::size_t N>
constexpr unsigned step(const std::array<unsigned, N>& values, unsigned value, int step) {
    return values[cycle(indexOf(values, value), N, step)];
}
}  // namespace detail

// Shared page clock. enter() is age zero.
struct Page {
    int age{}, focus{}, leave = -1;
    bool backward{}, entering{}, done{};
    license::Buttons buttons{};

    constexpr void enter(bool backwards) {
        age = 0;
        leave = -1;
        done = false;
        entering = backwards;
        backward = false;
        buttons = {};
    }
    constexpr bool finished() const { return done; }
    // Advances the clock. True while the page takes input, with this tick's edges.
    constexpr bool tick(Input input, license::Edges& edges, int leaving) {
        if (done) return false;
        ++age;
        edges = buttons.poll(input);
        if (leave >= 0) {
            if (++leave >= leaving) done = true;
            return false;
        }
        return age >= inputAge;
    }
    constexpr void leaveTo(bool back) {
        leave = 0;
        backward = back;
    }
};

// The VS or Battle select page: Solo Race or Balloon Battle first, Team Race or Coin Runners
// second, and Rules at the top right.
enum class Button { first, second, rules };

struct SelectFlow : Page {
    Button chosen{};

    constexpr void enter(bool backwards, Button at = Button::first) {
        Page::enter(backwards);
        focus = int(at);
    }

    // Measured: Up or Right from the first button and Down to the second. The other moves follow
    // the layout (Rules is above and right of both buttons).
    static constexpr Button moved(Button from, license::Direction d) {
        switch (from) {
            case Button::first:
                if (d.y > 0 || d.x > 0) return Button::rules;
                if (d.y < 0) return Button::second;
                break;
            case Button::second:
                if (d.y > 0) return Button::first;
                if (d.x > 0) return Button::rules;
                break;
            case Button::rules:
                if (d.x < 0 || d.y < 0) return Button::first;
                break;
        }
        return from;
    }

    constexpr Action step(Input input) {
        license::Edges edges;
        if (!tick(input, edges, selectLeave)) return Action::none;
        if (edges.move) {
            const auto next = moved(Button(focus), edges.move);
            if (next == Button(focus)) return Action::none;
            focus = int(next);
            return Action::focus;
        }
        if (edges.confirm) {
            chosen = Button(focus);
            leaveTo(false);
            return Action::accept;
        }
        if (edges.back) {
            leaveTo(true);
            return Action::back;
        }
        return Action::none;
    }
};

// A rules page: radio rows, the count row, then OK. Up and Down move between rows without
// wrapping. Left and Right move a radio row's cursor without changing its choice, and Confirm
// selects the cursor's option and steps to the next row; leaving the row by Up or Down keeps the
// previous choice. The count changes at once and wraps, and its Confirm steps to OK. OK and Back
// return to the select page with the choices kept.
template <class Spec>
struct RulesPage : Page {
    using Value = typename Spec::Rules;
    static constexpr int countRow = Spec::radios, okRow = Spec::radios + 1;

    bool retro{};
    Value rules{};
    unsigned cursor{};  // Radio option under the cursor on the focused row

    explicit constexpr RulesPage(bool isRetro = false) : retro(isRetro), rules(Spec::defaults(isRetro)) {}

    constexpr void enter() {
        Page::enter(false);
        focus = 0;
        cursor = Spec::option(rules, 0);
    }
    constexpr unsigned options(int row) const { return Spec::options(retro, row); }
    // The option a radio row shows as chosen.
    constexpr unsigned chosen(int row) const { return Spec::option(rules, row); }

    constexpr Action step(Input input) {
        license::Edges edges;
        if (!tick(input, edges, rulesLeave)) return Action::none;
        if (edges.move.y) {
            const int next = std::clamp(focus - edges.move.y, 0, okRow);
            if (next == focus) return Action::none;
            focus = next;
            if (focus < countRow) cursor = chosen(focus);
            return Action::focus;
        }
        if (edges.move.x) {
            if (focus == countRow) {
                rules = Spec::count(rules, edges.move.x);
                return Action::change;
            }
            if (focus > countRow) return Action::none;
            const int next = std::clamp(int(cursor) + edges.move.x, 0, int(options(focus)) - 1);
            if (next == int(cursor)) return Action::none;
            cursor = unsigned(next);
            return Action::focus;
        }
        if (edges.confirm) {
            if (focus == okRow) {
                leaveTo(false);
                return Action::accept;
            }
            const bool radio = focus < countRow;
            if (radio) rules = Spec::choose(rules, focus, cursor);
            ++focus;
            if (focus < countRow) cursor = chosen(focus);
            return radio ? Action::select : Action::next;
        }
        if (edges.back) {
            leaveTo(true);
            return Action::back;
        }
        return Action::none;
    }
};

// The VS rules page 0x73: class, CPU, vehicles, course order and items, then the race count.
struct VersusRules {
    using Rules = series::Rules;
    static constexpr int radios = 5;
    static constexpr Rules defaults(bool retro) { return series::defaults(retro); }
    static constexpr unsigned options(bool retro, int row) {
        switch (Row(row)) {
            case Row::engineClass: return classCount(retro);
            case Row::items: return itemSettings;
            default: return 3;
        }
    }
    static constexpr unsigned option(const Rules& rules, int row) {
        switch (Row(row)) {
            case Row::engineClass: return rules.engineClass;
            case Row::cpu: return rules.cpu;
            case Row::vehicles: return detail::vehicleIndex(rules.vehicles);
            case Row::order: return unsigned(rules.order);
            case Row::items: return rules.items;
            default: return 0;
        }
    }
    static constexpr Rules choose(Rules rules, int row, unsigned value) {
        switch (Row(row)) {
            case Row::engineClass: rules.engineClass = value; break;
            case Row::cpu: rules.cpu = value; break;
            case Row::vehicles: rules.vehicles = vehicleOptions.at(value); break;
            case Row::order: rules.order = Order(value); break;
            case Row::items: rules.items = value; break;
            default: break;
        }
        return rules;
    }
    static constexpr Rules count(Rules rules, int step) {
        rules.races = detail::step(raceCounts, rules.races, step);
        return rules;
    }
};
using RulesFlow = RulesPage<VersusRules>;

// Check Teams 0x74: the two teams of six and OK.
struct TeamsFlow : Page {
    constexpr Action step(Input input) {
        license::Edges edges;
        if (!tick(input, edges, teamsLeave)) return Action::none;
        if (edges.confirm) {
            leaveTo(false);
            return Action::accept;
        }
        if (edges.back) {
            leaveTo(true);
            return Action::back;
        }
        return Action::none;
    }
};

}  // namespace port::series
