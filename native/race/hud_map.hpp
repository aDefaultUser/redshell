#pragma once

#include <array>
#include <memory>

namespace native::course {
struct CourseAssets;
}

namespace native::race {

// Course map coordinates from the map model's posLD and posRU markers, or
// its geometry bounds without them. The longer side spans the square texture.
struct MapFrame {
    float centerX{}, centerZ{}, extent{1};
    bool mirror{};
    // Texture coordinates of a course position, top left (0, 0).
    std::array<float, 2> uv(float x, float z) const;
};

// Renders the course map model into the 220x220 HUD map texture once, with
// the original depth outline passes. Requires a current OpenGL 4.5 context.
class HudMap {
public:
    HudMap(const course::CourseAssets& assets, bool mirror);
    ~HudMap();
    HudMap(const HudMap&) = delete;
    HudMap& operator=(const HudMap&) = delete;

    // False for courses without map geometry. The HUD then omits the map.
    bool available() const;
    unsigned texture() const;  // RGBA8 with straight alpha, top row first
    const MapFrame& frame() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::race
