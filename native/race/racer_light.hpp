#pragma once

#include "archive.hpp"
#include "textures.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace native::race {

// The sun and ambient color of the race light set, plus the two light maps
// that shade drivers and gloss. Light objects are either fixed to the camera or
// rotated with it, so update once per view.
class RacerLighting {
public:
    struct Light {
        std::array<float, 3> position{};  // View space, at a distance of 1e10.
        std::array<std::uint8_t, 4> color{};
    };

    // Use the course's post effect lights, or the shared default set. A course
    // file that cannot be read falls back to the default with a diagnostic.
    // Invalid shared defaults are fatal.
    RacerLighting(const Archive& members, const Archive& common);

    // Row-major world-to-view rotation, as in the race View.
    void update(const std::array<float, 12>& view);

    const Light& sun() const { return sunLight; }
    std::array<std::uint8_t, 4> ambient() const { return ambientColor; }
    // Texture names lm_0 and lm_1 in that order.
    const std::array<Texture, 2>& maps() const { return images; }
    // True when the last update changed a light map.
    bool changed() const { return dirty; }
    // Course data that was skipped or approximated.
    const std::vector<std::string>& diagnostics() const { return notes; }

private:
    struct Source {
        std::array<float, 3> direction{};  // Zero when the origin and target coincide.
        std::array<std::uint8_t, 4> color{};
        unsigned type{}, flags{};
        bool world{}, valid{};
    };
    struct MapLight {
        unsigned source{};
        std::array<int, 3> color{};
        std::array<int, 64> falloff{};
    };
    std::array<Source, 16> sources{};
    std::array<std::uint8_t, 4> ambientColor{};
    std::array<std::vector<MapLight>, 2> mapLights;
    Light sunLight;
    std::array<Texture, 2> images;
    std::array<std::array<int, 3>, 16> lastDirections{};
    std::vector<std::string> notes;
    bool dirty{}, initialized{};

    void readLights(std::span<const std::uint8_t> file);
    void readMaps(std::span<const std::uint8_t> file, std::span<const std::uint8_t> lights);
};

}  // namespace native::race
