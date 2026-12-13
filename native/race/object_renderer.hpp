#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "race_grid.hpp"

namespace native::course {
struct CourseAssets;
}

namespace native::race {

struct RaceFrame;
struct Selection;

// Course objects from the course route and object archives: item boxes,
// trackside figures, flags, signs, the airship and the sun, plus the starting
// official with its rod and countdown lamps from the common archive.
// Construct, update and draw in a current OpenGL 4.5 context.
class ObjectRenderer {
public:
    ObjectRenderer(const std::filesystem::path& files, const std::filesystem::path& mod,
                   const course::CourseAssets& assets, const Selection& selection, const rider::Grid& grid);
    ~ObjectRenderer();
    ObjectRenderer(const ObjectRenderer&) = delete;
    ObjectRenderer& operator=(const ObjectRenderer&) = delete;

    // Once per simulation update, in order. Object motion follows the frame's
    // animation tick, which restarts when the race scene restarts at the grid.
    // The starting official follows the player's kart from grid tick 1.
    void update(const RaceFrame& frame);
    // Draw into the bound 608x456 target after the course, with depth from the
    // course pass. Fractional frames blend neighbouring object states. GL
    // state is restored and destination alpha is preserved.
    void draw(const RaceFrame& frame);
    // Draw the blended parts of item objects that draw() leaves out, after the racers so that a
    // kart behind an effect cannot cover it. Translucent parts that write depth without blending
    // stay in draw(). Nothing is bound when no item has blended parts.
    void drawItemEffects(const RaceFrame& frame);
    // Objects and materials left out because their data is not drawable, as
    // "name: reason". Course data errors outside the object resources throw.
    const std::vector<std::string>& diagnostics() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::race
