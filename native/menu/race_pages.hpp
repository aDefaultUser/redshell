#pragma once

#include "grand_prix.hpp"
#include "trial_results.hpp"

#include <array>
#include <filesystem>
#include <memory>

namespace native::menu {

// The Grand Prix pause page, quit confirmation, race results, cup totals and
// next race choice, and the Time Trial results, records and choice, built from the edition's race layouts, animations,
// messages and fonts. PAL shows the GameCube controller help and Retro Rewind
// the Wii Wheel help, as on the supplied pause recordings. A current OpenGL 4.5
// context is required from construction through destruction.
class RacePages {
public:
    RacePages(const std::filesystem::path& files, const std::filesystem::path& mod);
    ~RacePages();
    RacePages(const RacePages&) = delete;
    RacePages& operator=(const RacePages&) = delete;

    // Draw over the bound race HUD target. Drivers are in registration order.
    // The fraction moves the displayed tick toward the next one.
    void draw(const grand_prix::Flow& flow, const std::array<unsigned, grand_prix::fieldSize>& drivers, float fraction);
    // The Time Trial results, record list and choice over the race HUD target.
    void draw(const trial_results::Flow& flow, const trial_results::Summary& summary, float fraction);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::menu
