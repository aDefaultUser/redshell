#pragma once

#include "back_model.hpp"
#include "driver_material.hpp"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace native::race {

// One std140 uniform block of the racer shaders, in their field order.
struct RacerMaterial {
    std::int32_t config[4]{};  // Stages, alpha compare, constant alpha (bit 8 and value), channels.
    std::int32_t stage[16][4]{};
    std::int32_t swaps[4][4]{};
    std::int32_t regs[4][4]{};
    std::int32_t konst[4][4]{};
    std::int32_t control[2][4]{};  // Color and alpha channel control.
    float tint[2][4]{};            // Material color registers.
    std::int32_t generator[8][4]{};  // 0 texture coordinates, 1 object normal, 2 view normal.
    float rows[16][4]{};             // Two rows of the 2x3 transform per generator.
};

// Opaque parts store a zero destination alpha. Translucent parts keep it.
RacerMaterial racerMaterial(const back::Material& material, const driver::MaterialProgram& program,
                            bool viewReflection, bool translucent);

// The single stage of the kart shadow volume, which writes the C0 alpha of 64.
RacerMaterial shadowMaterial(bool retro);

// One flag per shape of the named mesh. Skinned shapes that load per-vertex
// texture matrices reflect view-space normals. Other shapes, including rigid
// eyes and every vehicle part, keep the identity texture matrix and reflect
// object-space normals.
std::vector<bool> viewReflections(std::span<const std::uint8_t> brres, std::string_view mesh);

}  // namespace native::race
