#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "back_model.hpp"

namespace native::driver {

// One decoded color and alpha combine, texture/raster order and constant selection.
struct MaterialStage {
    unsigned color{}, alpha{}, order{}, konst{}, indirect{};
    bool operator==(const MaterialStage&) const = default;
};

struct MaterialProgram {
    std::vector<MaterialStage> stages;
    std::array<std::array<unsigned, 4>, 4> swap{};
    unsigned alphaCompare{}, depthMode{}, blendMode{}, destinationAlpha{};
    unsigned indirectCount{}, indirectOrder{};
    bool translucent{};
    bool operator==(const MaterialProgram&) const = default;
};

// Returned in Model::materials order. The result owns every stage.
std::vector<MaterialProgram> readMaterials(std::span<const std::uint8_t> brres, const back::Model& model,
                                           std::string_view attachment = {});

}  // namespace native::driver
