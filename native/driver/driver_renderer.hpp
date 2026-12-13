#pragma once

#include "driver_motion.hpp"

#include <filesystem>
#include <memory>

namespace native::driver {

// The selected driver's 256 by 256 pane, including the kart after confirmation.
// Construct and destroy in a current OpenGL 4.5 context.
class Renderer {
public:
    explicit Renderer(const std::filesystem::path& files, const std::filesystem::path& mod = {});
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    // Use the default kart for the selected weight if vehicleId is omitted.
    // An unsupported choice leaves the previous selection intact.
    bool select(unsigned driverId, int vehicleId = -1, unsigned costume = 0);
    Texture render(State state);
    back::Vector reflectionRow(State state) const;

    // Render an icon for this driver without changing the current selection.
    // Returns an empty texture for incompatible vehicles or missing icon sizes.
    Texture badge(unsigned vehicleId, int width, int height);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native::driver
