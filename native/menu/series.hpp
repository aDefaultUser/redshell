#pragma once

#include "grand_prix.hpp"
#include "logic/battle_logic.hpp"
#include "logic/series_logic.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Local VS series on top of the Grand Prix race flow. The rules choose the class, CPU skill,
// vehicles, course order, items and length, and the select page solo or teams. Each race scores with grand_prix::placePoints,
// the registration grid and points carry over through race::Selection, and plan() tells
// grand_prix::Flow how many races to run and where each next course comes from.
namespace native::series {

using grand_prix::Course;
using grand_prix::fieldSize;
using Points = std::array<unsigned, fieldSize>;
using port::series::Rules;

inline constexpr unsigned teamCount = 2;
// Seeds the random course order, so a series with the same rules repeats.
inline constexpr std::uint32_t defaultSeed = 0x5e71e5u;

// Balanced teams of six. Registration slots alternate, so the player leads team zero and
// each team holds every other CPU.
constexpr unsigned team(unsigned racer) { return racer % teamCount; }

std::array<unsigned, teamCount> teamTotals(const Points& points);
// Teams by descending round wins (battles), then total. Equal teams keep team order and
// share a place. VS series have no wins.
struct TeamStanding {
    unsigned team{}, total{}, place{}, wins{};
};
std::array<TeamStanding, teamCount> teamStandings(const Points& points, std::array<unsigned, teamCount> wins = {});

// Every course of the edition's offline cups, in cup order with the first track version.
std::vector<Course> catalog(bool retro);

// The course of each race. Choose fixes only the first, In order continues through the
// catalog from it and Random draws the rest from a seeded shuffle, repeating the catalog
// only when the series is longer.
std::vector<Course> courses(const Rules& rules, Course first, std::span<const Course> all,
                            std::uint32_t seed = defaultSeed);
grand_prix::Plan plan(const Rules& rules, Course first, std::span<const Course> all, std::uint32_t seed = defaultSeed);

// The player's entry for the first race, with the rules' class, CPU skill and vehicles.
struct Entry {
    unsigned driver{}, costume{}, vehicle{1}, transmission{};
    bool automatic{};
};
race::Selection firstRace(const Rules& rules, bool retro, const Entry& entry, Course course);

// Battle stage groups by menu index: race::battleGroupSize stages each, the last possibly fewer.
constexpr unsigned stageGroups(bool retro, unsigned stages) {
    const unsigned size = race::battleGroupSize(retro);
    return std::max(1u, (stages + size - 1) / size);
}
constexpr unsigned groupStages(bool retro, unsigned stages, unsigned group) {
    const unsigned size = race::battleGroupSize(retro), first = group * size;
    return first < stages ? std::min(size, stages - first) : 1;
}

// Offline Battle rounds over the edition's stages by menu index. Rounds continue until a side
// has the rules' wins. Choose asks for every stage; In order and Random repeat their list.
grand_prix::Plan battlePlan(const port::battle::Rules& rules, bool retro, unsigned firstStage, unsigned stages,
                            std::uint32_t seed = defaultSeed);
race::Selection firstBattle(const port::battle::Rules& rules, port::battle::Game game, bool retro, const Entry& entry,
                            unsigned stage);

}  // namespace native::series
