#pragma once

#include <functional>
#include <memory>

#include "archive.hpp"

namespace native::course {

struct CourseAssets;
struct View;

// Requires a current OpenGL 4.5 context throughout the object's lifetime.
class CourseRenderer {
public:
    static constexpr int width = 608;
    static constexpr int height = 456;
    explicit CourseRenderer(const CourseAssets& assets);
    // Retro Rewind's code keeps the glow out of the picture, so `glow` is
    // false for its courses. Disc courses blend it in.
    CourseRenderer(const Archive& members, const Archive& common, bool glow = true);
    ~CourseRenderer();
    CourseRenderer(const CourseRenderer&) = delete;
    CourseRenderer& operator=(const CourseRenderer&) = delete;

    // Draw the 608x456 scene in the display pass's top-down row order.
    // Clear target depth to 1 before drawing. Destination alpha is preserved.
    // Use a complete View, including the vertical field of view and aspect.
    void draw(const View& view, float tick = 0);
    // Draw offscreen and return opaque RGBA8, before camera and HUD effects.
    Bytes render(const View& view, float tick = 0);
    // The scene layers draw into the same color and depth attachments. The
    // course's depth blur and glow follow them, before mirroring and the HUD.
    Bytes compose(const View& view, float tick, const std::function<void()>& world, const std::function<void()>& hud,
                  unsigned fade, bool mirror);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::course
