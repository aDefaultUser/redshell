#pragma once

// Translation of the BP pixel pipeline state into what the Vulkan renderer needs:
// the per-draw uniform block read by the TEV uber-shader and the fixed-function
// pipeline state (blending, depth, culling, write masks).

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "gx/regs.h"

namespace redshell::gx {

// Matches `layout(std140) uniform Draw` in the fragment shader: only 16-byte members.
struct DrawUniforms {
    // x: TEV stages, y: alpha compare register, z: flags (kFlag*) | constant alpha << 8,
    // w: fog function
    int32_t config[4];
    // x: indirect stages, y: z texture operation, z: z texture type, w: z texture bias
    int32_t ztex[4];
    // Per stage: color combiner, alpha combiner, order (texmap | texcoord << 3 |
    // texture enabled << 6 | ras channel << 7), konst select (color | alpha << 5).
    int32_t stage[16][4];
    int32_t stage_ind[16][4];  // x: the stage's indirect command (BP 0x10 + stage)
    int32_t swap[4][4];        // swap tables: source channel for r, g, b, a
    int32_t color[4][4];       // PREV, REG0, REG1, REG2 (signed 11-bit)
    int32_t konst[4][4];       // K0-K3 (8-bit)
    // Per texture map: x: EFB copy conversion (kConvert*), y, z: width, height in texels.
    int32_t texture[8][4];
    // Per indirect stage: texture map, texture coordinate, s and t scale shifts.
    int32_t ind_stage[4][4];
    // Rows of the three indirect matrices (xyz); row 0 w holds 2^(scale - 17).
    float ind_matrix[6][4];
    // Per texture coordinate: x, y: SU_SSIZE / SU_TSIZE + 1, the texels per normalized unit.
    float texcoord_scale[8][4];
    float fog[4];        // a, b magnitude / 2^24, 2^-(b shift), c
    float fog_color[4];  // rgb, w: 1 for orthographic fog
};
static_assert(sizeof(DrawUniforms) % 16 == 0);

inline constexpr int32_t kFlagNoAlpha = 1;        // the EFB format stores no alpha (reads as 255)
inline constexpr int32_t kFlagConstantAlpha = 2;  // GXSetDstAlpha: store config.z >> 8 as alpha
inline constexpr int32_t kFlagBlending = 4;       // blending reads the source alpha

// How an EFB copy's RGBA texels are reinterpreted when sampled, by copy format.
enum ConvertMode : int32_t {
    kConvertNone = 0,       // RGBA
    kConvertIntensity = 1,  // I4/I8: Y in every channel
    kConvertIntensityAlpha = 2,  // IA4/IA8: Y in rgb, alpha kept
    kConvertOpaque = 3,     // RGB565 and friends: alpha forced to 1
    kConvertRed = 4,        // R4/R8: red in every channel
    kConvertRedAlpha = 5,   // RA4/RA8: red in rgb, alpha kept
    kConvertAlpha = 6,      // A8: alpha in every channel
    kConvertGreen = 7,
    kConvertBlue = 8,
    kConvertRG = 9,         // RG8: (r, g) as (intensity, alpha)
    kConvertGB = 10,
    // Depth copies hold the 24-bit depth as (high, middle, low) bytes in rgb.
    kConvertZ16 = 11,   // Z16: IA8 layout, intensity the middle byte, alpha the high byte
    kConvertZ16L = 12,  // Z16L: intensity the low byte, alpha the middle byte
};

// Applies `mode` to an RGBA8 texel of an EFB copy as the TEV shader does when it samples
// the copy: the texel the copy stands for.
void convert_copy_texel(int32_t mode, uint8_t rgba[4]);

void build_draw_uniforms(const Registers& regs, DrawUniforms& out);

struct PipelineState {
    uint8_t blend_enable = 0;
    uint8_t src_factor = 1;  // GX source factor (0-7)
    uint8_t dst_factor = 0;  // GX destination factor (0-7)
    uint8_t subtract = 0;
    uint8_t write_mask = 0xF;  // VkColorComponentFlags
    uint8_t depth_test = 0;
    uint8_t depth_write = 0;
    uint8_t depth_func = 7;  // GX compare = VkCompareOp
    uint8_t cull = 0;        // 0 none, 1 back, 2 front
    uint8_t no_alpha = 0;    // destination alpha reads as one
    uint8_t constant_alpha = 0;  // GXSetDstAlpha: the stored alpha is a constant
    uint8_t logic_enable = 0;
    uint8_t logic_op = 3;    // GX logic operation (same order as VkLogicOp)
    uint8_t ztex = 0;        // the fragment shader replaces or offsets depth (z textures)
    uint8_t alpha_test = 0;  // the alpha compare can fail (discarding keeps depth tests late)

    bool operator==(const PipelineState&) const = default;
};

struct PipelineStateHash {
    size_t operator()(const PipelineState& s) const;
};

// The fixed-function state for a draw. `skip` is set when GX would cull every
// triangle (cull mode "all") or write nothing at all.
PipelineState pipeline_state(const Registers& regs, bool lines_or_points, bool* skip);

// Number of TEV stages and indirect stages in use.
inline uint32_t tev_stages(const Registers& r) { return bits(r.bp[bp::kGenMode], 10, 4) + 1; }
inline uint32_t indirect_stages(const Registers& r) { return std::min(bits(r.bp[bp::kGenMode], 16, 3), 4u); }

// The texture map and coordinate indirect stage `stage` (0-3) reads (BP 0x27).
struct IndirectOrder {
    uint32_t texmap, texcoord;
};
inline IndirectOrder indirect_order(const Registers& r, uint32_t stage) {
    const uint32_t ref = r.bp[bp::kIndRef];
    return {bits(ref, 6 * stage, 3), bits(ref, 6 * stage + 3, 3)};
}

// The texture map, texture coordinate and enable of TEV stage `stage`.
struct TevOrder {
    uint32_t texmap, texcoord, channel;
    bool enabled;
};
TevOrder tev_order(const Registers& r, uint32_t stage);

}  // namespace redshell::gx
