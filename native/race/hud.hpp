#pragma once

#include "menu/menu_draw.hpp"

#include <filesystem>
#include <memory>
#include <vector>

namespace native::course {
struct CourseAssets;
}

namespace native::race {

struct RaceFrame;
struct Selection;

// The single-player race HUD: minimap with racer markers, lap, race time,
// item window, place and the start countdown, plus the Retro Rewind music
// caption, and the Grand Prix heading and course name over the course
// flyover. It reads the original race layouts, animations, messages, fonts
// and the course map model. A current OpenGL 4.5 context is required from
// construction through destruction, and the constructor renders the map.
class Hud {
public:
    Hud(const std::filesystem::path& files, const std::filesystem::path& mod, const course::CourseAssets& assets,
        const Selection& selection);
    ~Hud();
    Hud(const Hud&) = delete;
    Hud& operator=(const Hud&) = delete;

    // Advance the place animation once per simulation tick with that tick's
    // newest frame. The four most recent states are kept by status.tick, so
    // the delayed frames that draw receives, including the fraction 1
    // endpoint, find the state of their own tick. Repeated ticks are ignored.
    void update(const RaceFrame& frame);
    // Draw over the bound 608x456 framebuffer, top row first. Everything but
    // the place animation follows from the frame's grid tick and status.
    // Fractional frames move the map markers without advancing animations.
    void draw(const RaceFrame& frame);
    // The quads of the last draw, in clip coordinates of the 640x528 layout
    // target. For comparisons only.
    const std::vector<menu::Quad>& quads() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::race
