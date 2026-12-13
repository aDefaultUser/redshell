#pragma once

#include "race_grid.hpp"
#include "race_scene.hpp"

#include <filesystem>
#include <memory>

namespace native::course {
struct CourseAssets;
}

namespace native::race {

struct RaceFrame;

// Grand Prix drivers, vehicles, wheels and kart shadows. Construct, draw and
// destroy with the race's OpenGL 4.5 context current. Drawing targets the bound
// 608x456 RGBA8 and 32-bit float depth framebuffer, before the vertical filter
// and mirroring, and restores the OpenGL state it changes.
class RacerRenderer {
public:
    RacerRenderer(const std::filesystem::path& files, const std::filesystem::path& mod,
                  const course::CourseAssets& assets, const Selection& selection, const rider::Grid& grid);
    ~RacerRenderer();
    RacerRenderer(const RacerRenderer&) = delete;
    RacerRenderer& operator=(const RacerRenderer&) = delete;

    // Call exactly once per simulation step with the newly simulated frame.
    void update(const RaceFrame& frame);
    // Call for every presentation, including fractional frames between two steps.
    // The racer layer resets destination alpha, accumulates the kart shadow volumes
    // in it, darkens the shadowed pixels and leaves alpha at 255.
    void draw(const RaceFrame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::race
