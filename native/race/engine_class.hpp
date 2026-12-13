#pragma once

#include <algorithm>
#include <array>

#include "driver.hpp"
#include "race_scene.hpp"

namespace native::race {

// The live race's engine class. PAL races run the menu class. The Retro Rewind menu keeps
// 100cc in the mirror flag and 200cc and 500cc in the lower rows. Its live race clears mirror
// and runs engine and CPU modes 1, 2, 1 and 0 for 100cc, 150cc, 200cc and 500cc, with class
// multipliers 1, 1, 5/3 and 3 times the course's STGI factor (803D0934). Only Retro reads that
// factor.
struct EngineClass {
    unsigned engine{};  // also the Grand Prix CPU mode
    course::SpeedClass speed{};
    unsigned cc{};  // the class the menu shows: 50, 100 or 150, or Retro 100, 150, 200 or 500
};

inline EngineClass engineClass(const Selection& selection, bool retro, float stageFactor) {
    constexpr std::array<float, 3> performance{.8f, .9f, 1};
    const unsigned menuClass = std::min(selection.engineClass, 2u);
    if (!retro) return {menuClass, {performance[menuClass]}, std::array{50u, 100u, 150u}[menuClass]};
    const bool hundred = selection.mirror;
    const unsigned engine = hundred ? 1 : menuClass;
    constexpr std::array<float, 3> multipliers{3, 5.f / 3, 1};
    const float multiplier = hundred ? 1 : multipliers[menuClass];
    return {engine,
            {performance[engine], multiplier * stageFactor, !hundred && menuClass < 2, selection.trial != Trial::none},
            hundred ? 100 : std::array{500u, 200u, 150u}[menuClass]};
}

}  // namespace native::race
