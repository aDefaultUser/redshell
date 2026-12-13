#include "series.hpp"

#include "logic/cup_logic.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace native::series {

std::array<unsigned, teamCount> teamTotals(const Points& points) {
    std::array<unsigned, teamCount> totals{};
    for (unsigned racer = 0; racer < points.size(); ++racer) totals[team(racer)] += points[racer];
    return totals;
}

std::array<TeamStanding, teamCount> teamStandings(const Points& points, std::array<unsigned, teamCount> wins) {
    const auto totals = teamTotals(points);
    std::array<TeamStanding, teamCount> order{};
    for (unsigned t = 0; t < teamCount; ++t) order[t] = {t, totals[t], 0, wins[t]};
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
        return a.wins != b.wins ? a.wins > b.wins : a.total > b.total;
    });
    for (unsigned i = 1; i < teamCount; ++i) {
        const bool level = order[i].wins == order[i - 1].wins && order[i].total == order[i - 1].total;
        order[i].place = level ? order[i - 1].place : i;
    }
    return order;
}

std::vector<Course> catalog(bool retro) {
    // PAL offers the cups open on a new license, as the Grand Prix does.
    const unsigned mask = port::cup::cupMask(0, 0);
    std::vector<Course> all;
    for (int cup = 0; cup < (retro ? port::cup::retroCount : 8); ++cup) {
        if (!retro && !(mask & (1u << cup))) continue;
        for (unsigned race = 0; race < grand_prix::cupRaces; ++race) all.push_back({unsigned(cup), race, 0});
    }
    return all;
}

std::vector<Course> courses(const Rules& rules, Course first, std::span<const Course> all, std::uint32_t seed) {
    using port::series::Order;
    std::vector<Course> result{first};
    if (rules.order == Order::choose || all.empty()) return result;
    const auto found = std::find_if(all.begin(), all.end(), [&](const Course& c) {
        return c.cup == first.cup && c.race == first.race;
    });
    const std::size_t start = found == all.end() ? 0 : std::size_t(found - all.begin());
    if (rules.order == Order::inOrder) {
        for (unsigned i = 1; i < rules.races; ++i) result.push_back(all[(start + i) % all.size()]);
        return result;
    }
    // The first pass shuffles the catalog without the first course, later passes all of it.
    std::vector<std::size_t> deck;
    for (std::size_t i = 0; i < all.size(); ++i)
        if (i != start) deck.push_back(i);
    std::uint32_t state = seed ? seed : 1;
    auto shuffle = [&] {
        for (std::size_t i = deck.size(); i > 1; --i) {
            // xorshift32
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            std::swap(deck[i - 1], deck[state % i]);
        }
    };
    shuffle();
    while (result.size() < rules.races) {
        if (deck.empty()) {
            for (std::size_t i = 0; i < all.size(); ++i) deck.push_back(i);
            shuffle();
        }
        result.push_back(all[deck.back()]);
        deck.pop_back();
    }
    return result;
}

grand_prix::Plan plan(const Rules& rules, Course first, std::span<const Course> all, std::uint32_t seed) {
    grand_prix::Plan result;
    result.races = rules.races;
    result.chooseCourse = rules.order == port::series::Order::choose;
    result.teams = rules.teams;
    result.courses = courses(rules, first, all, seed);
    return result;
}

grand_prix::Plan battlePlan(const port::battle::Rules& rules, bool retro, unsigned firstStage, unsigned stages,
                            std::uint32_t seed) {
    const unsigned group = race::battleGroupSize(retro);
    std::vector<Course> all;
    for (unsigned stage = 0; stage < stages; ++stage) all.push_back({stage / group, stage % group, 0});
    grand_prix::Plan result;
    result.races = std::numeric_limits<unsigned>::max();
    result.chooseCourse = rules.order == port::series::Order::choose;
    result.teams = rules.teams;
    result.battle = true;
    result.wins = rules.wins;
    const Course first{firstStage / group, firstStage % group, 0};
    if (!result.chooseCourse)
        result.courses = courses({.races = std::max(stages, 1u), .order = rules.order}, first, all, seed);
    return result;
}

race::Selection firstBattle(const port::battle::Rules& rules, port::battle::Game game, bool retro, const Entry& entry,
                            unsigned stage) {
    using port::engine::Vehicles;
    race::Selection choice;
    const unsigned group = race::battleGroupSize(retro);
    choice.cup = stage / group;
    choice.race = stage % group;
    choice.driver = entry.driver;
    choice.costume = entry.costume;
    choice.vehicle = entry.vehicle;
    choice.automatic = entry.automatic;
    choice.transmission = retro ? entry.transmission : 0;
    // Battles run engine class 0 (performance 0.8) in both editions.
    choice.engineClass = 0;
    choice.cpuMode = rules.cpu;
    choice.cpuVehicles = rules.vehicles == Vehicles::karts   ? rider::Vehicles::karts
                         : rules.vehicles == Vehicles::bikes ? rider::Vehicles::bikes
                                                             : rider::Vehicles::both;
    choice.mixedVehicles = rules.vehicles == Vehicles::both;
    choice.battle = game == port::battle::Game::coin ? race::Battle::coin : race::Battle::balloon;
    choice.teams = rules.teams;
    choice.seed = defaultSeed;
    choice.itemSetting = rules.items;
    return choice;
}

race::Selection firstRace(const Rules& rules, bool retro, const Entry& entry, Course course) {
    using port::engine::Vehicles;
    const auto speed = port::series::classOption(retro, rules.engineClass);
    race::Selection choice;
    choice.cup = course.cup;
    choice.race = course.race;
    choice.variant = course.variant;
    choice.driver = entry.driver;
    choice.costume = entry.costume;
    choice.vehicle = entry.vehicle;
    choice.automatic = entry.automatic;
    choice.transmission = retro ? entry.transmission : 0;
    choice.seriesRaces = rules.races;
    choice.teams = rules.teams;
    choice.engineClass = speed.engineClass;
    choice.mirror = speed.mirror;
    choice.cpuMode = rules.cpu;
    choice.cpuVehicles = rules.vehicles == Vehicles::karts   ? rider::Vehicles::karts
                         : rules.vehicles == Vehicles::bikes ? rider::Vehicles::bikes
                                                             : rider::Vehicles::both;
    choice.itemSetting = rules.items;
    return choice;
}

}  // namespace native::series
