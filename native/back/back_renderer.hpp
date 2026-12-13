#pragma once

#include <array>
#include <filesystem>
#include <memory>

namespace native::back {

// The requested item and the currently visible model can differ during a fade.
// Start on the first section tick, then advance exactly once per menu tick.
struct BackSelection {
    int model{};
    unsigned tick{}, alpha{};
    std::array<float,3> reflection{0,0,1};
    void advance(int requested);
};

class BackRenderer {
public:
    // filesDir is the extracted files directory. An optional mod directory can
    // supply the Single Player lighting, as in MenuResources.
    explicit BackRenderer(const std::filesystem::path& filesDir, const std::filesystem::path& modDir = {});
    ~BackRenderer();
    BackRenderer(const BackRenderer&) = delete;
    BackRenderer& operator=(const BackRenderer&) = delete;

    // Draw into the current framebuffer after the stripes and before the ribbons.
    // Model order is trophy, watch, flag, balloon. The new model starts on tick 0.
    void draw(unsigned tick, int model, unsigned alpha = 255, float fraction = 0,
              std::array<float,3> reflection = {0,0,1});
    void draw(const BackSelection& state) { draw(state.tick, state.model, state.alpha, 0, state.reflection); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::back
