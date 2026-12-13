#pragma once

#include <array>

#include "series_logic.hpp"

// Offline Battle: Balloon Battle and Coin Runners are the select page's two games (series::SelectFlow),
// the rules page 0x77 has no class row, and the stage is chosen by group (PAL 0x78, Retro Rewind's
// cup page 0x6e), then by entry with the Time Trial course flow and its start dialog.
namespace port::battle {

using license::Input;
using series::Action;
using series::Order;

enum class Game { balloon, coin };

inline constexpr std::array<unsigned, 6> winCounts{2, 3, 4, 5, 8, 10};

// Recommended (Retro Rewind Balanced), Frantic (Aggressive) and Basic (Strategic). Battles have no
// setting without items.
inline constexpr unsigned itemSettings = 3;

struct Rules {
    // PAL battles are team battles. Retro Rewind follows its Team Battle setting (0x68000), off by
    // default. Not a row of the rules page.
    bool teams{};
    unsigned cpu = 1;  // CPU skill, 0 to 2
    engine::Vehicles vehicles = engine::Vehicles::both;
    Order order = Order::choose;
    unsigned items{};  // Index into the item options
    unsigned wins = 2;
    constexpr bool operator==(const Rules&) const = default;
};

constexpr Rules defaults(bool retro) { return {.teams = !retro}; }

enum class Row { cpu, vehicles, order, items, wins, ok };

struct BattleRules {
    using Rules = battle::Rules;
    static constexpr int radios = 4;
    static constexpr Rules defaults(bool retro) { return battle::defaults(retro); }
    static constexpr unsigned options(bool, int row) { return Row(row) == Row::items ? itemSettings : 3; }
    static constexpr unsigned option(const Rules& rules, int row) {
        switch (Row(row)) {
            case Row::cpu: return rules.cpu;
            case Row::vehicles: return series::detail::vehicleIndex(rules.vehicles);
            case Row::order: return unsigned(rules.order);
            case Row::items: return rules.items;
            default: return 0;
        }
    }
    static constexpr Rules choose(Rules rules, int row, unsigned value) {
        switch (Row(row)) {
            case Row::cpu: rules.cpu = value; break;
            case Row::vehicles: rules.vehicles = series::vehicleOptions.at(value); break;
            case Row::order: rules.order = Order(value); break;
            case Row::items: rules.items = value; break;
            default: break;
        }
        return rules;
    }
    static constexpr Rules count(Rules rules, int step) {
        rules.wins = series::detail::step(winCounts, rules.wins, step);
        return rules;
    }
};
using RulesFlow = series::RulesPage<BattleRules>;

// PAL opens on Block Plaza, its first stage. Retro Rewind opens on the purple group with Wii Chain
// Chomp Wheel, stage 28 of the supplied pack (battle retro-second f1810 and f1970); where the
// profile or pack names it was not found, so a smaller pack opens on its first stage.
inline constexpr unsigned retroFirstStage = 28;
constexpr unsigned firstStage(bool retro, unsigned stages) {
    return retro && retroFirstStage < stages ? retroFirstStage : 0;
}

// The stage group page. Left or Up and Right or Down step through the groups and wrap. Confirm
// opens the group's stages on the same tick; Back returns to the drift page after the cup page's
// leave time.
struct GroupFlow : series::Page {
    static constexpr int backLeave = 15;
    unsigned groups{1}, group{};

    constexpr void enter(bool backwards) {
        Page::enter(backwards);
        focus = int(group);
    }

    constexpr Action step(Input input) {
        license::Edges edges;
        if (!tick(input, edges, backLeave)) return Action::none;
        if (const int move = edges.move.x ? edges.move.x : -edges.move.y; move && groups > 1) {
            focus = int(series::detail::cycle(unsigned(focus), groups, move));
            return Action::focus;
        }
        if (edges.confirm) {
            group = unsigned(focus);
            return Action::accept;
        }
        if (edges.back) {
            leaveTo(true);
            return Action::back;
        }
        return Action::none;
    }
};

}  // namespace port::battle
