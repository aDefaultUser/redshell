#include "gx/tev.h"

#include <bit>
#include <cmath>
#include <cstring>

namespace redshell::gx {
namespace {

int32_t sign_extend11(uint32_t value) { return static_cast<int32_t>(value << 21) >> 21; }

// The three indirect matrices: 2x3, 11-bit signed elements with 10 fractional bits,
// stored column by column (BP 0x06-0x0E) with a 6-bit power-of-two scale spread over them.
void indirect_matrices(const Registers& r, float out[6][4]) {
    for (uint32_t m = 0; m < 3; ++m) {
        const uint32_t a = r.bp[bp::kIndMatrix + 3 * m], b = r.bp[bp::kIndMatrix + 3 * m + 1];
        const uint32_t c = r.bp[bp::kIndMatrix + 3 * m + 2];
        const int scale = static_cast<int>(bits(a, 22, 2) | bits(b, 22, 2) << 2 | bits(c, 22, 2) << 4);
        const uint32_t columns[3] = {a, b, c};
        for (int col = 0; col < 3; ++col) {
            out[2 * m][col] = static_cast<float>(sign_extend11(bits(columns[col], 0, 11))) / 1024.0f;
            out[2 * m + 1][col] = static_cast<float>(sign_extend11(bits(columns[col], 11, 11))) / 1024.0f;
        }
        out[2 * m][3] = std::ldexp(1.0f, scale - 17);
        out[2 * m + 1][3] = 0.0f;
    }
}

// The 20-bit float format of the fog registers: sign, 8-bit exponent, 11-bit mantissa.
float fog_float(uint32_t value) {
    return std::bit_cast<float>((bits(value, 19, 1) << 31) | (bits(value, 11, 8) << 23) | (bits(value, 0, 11) << 12));
}

}  // namespace

TevOrder tev_order(const Registers& r, uint32_t stage) {
    const uint32_t value = r.bp[bp::kTevOrder0 + stage / 2] >> (stage % 2 ? 12 : 0);
    return {bits(value, 0, 3), bits(value, 3, 3), bits(value, 7, 3), bits(value, 6, 1) != 0};
}

void convert_copy_texel(int32_t mode, uint8_t rgba[4]) {
    const uint8_t r = rgba[0], g = rgba[1], b = rgba[2], a = rgba[3];
    const float y = std::clamp((0.257f * r + 0.504f * g + 0.098f * b + 16.0f) / 255.0f, 0.0f, 1.0f);
    const auto intensity = static_cast<uint8_t>(std::lround(y * 255.0f));
    auto set = [rgba](uint8_t i, uint8_t alpha) { rgba[0] = rgba[1] = rgba[2] = i, rgba[3] = alpha; };
    switch (mode) {
        case kConvertIntensity: set(intensity, intensity); break;
        case kConvertIntensityAlpha: set(intensity, a); break;
        case kConvertOpaque: rgba[3] = 255; break;
        case kConvertRed: set(r, r); break;
        case kConvertRedAlpha: set(r, a); break;
        case kConvertAlpha: set(a, a); break;
        case kConvertGreen: set(g, g); break;
        case kConvertBlue: set(b, b); break;
        case kConvertRG: set(r, g); break;
        case kConvertGB: set(g, b); break;
        case kConvertZ16: set(g, r); break;
        case kConvertZ16L: set(b, g); break;
        default: break;
    }
}

void build_draw_uniforms(const Registers& r, DrawUniforms& out) {
    std::memset(&out, 0, sizeof out);
    const uint32_t stages = tev_stages(r);
    const uint32_t pixel_format = bits(r.bp[bp::kPeControl], 0, 3);
    const uint32_t fog_select = bits(r.bp[bp::kFog0 + 3], 21, 3);
    out.config[0] = static_cast<int32_t>(stages);
    out.config[1] = static_cast<int32_t>(r.bp[bp::kAlphaCompare]);
    const uint32_t dst_alpha = r.bp[bp::kConstantAlpha];
    int32_t flags = pixel_format == 1 ? 0 : kFlagNoAlpha;  // only RGBA6_Z24 keeps alpha
    if (bits(dst_alpha, 8, 1)) flags |= kFlagConstantAlpha | static_cast<int32_t>(bits(dst_alpha, 0, 8)) << 8;
    if (bits(r.bp[bp::kBlendMode], 0, 1)) flags |= kFlagBlending;
    out.config[2] = flags;
    out.config[3] = static_cast<int32_t>(fog_select);
    out.ztex[0] = static_cast<int32_t>(indirect_stages(r));
    out.ztex[1] = static_cast<int32_t>(bits(r.bp[bp::kZTexMode], 2, 2));
    out.ztex[2] = static_cast<int32_t>(bits(r.bp[bp::kZTexMode], 0, 2));
    out.ztex[3] = static_cast<int32_t>(bits(r.bp[bp::kZTexBias], 0, 24));

    for (uint32_t s = 0; s < 16; ++s) {
        const TevOrder order = tev_order(r, s);
        const uint32_t ksel = r.bp[bp::kTevKSel0 + s / 2] >> (s % 2 ? 10 : 0);
        out.stage[s][0] = static_cast<int32_t>(r.bp[bp::kTevColor0 + 2 * s]);
        out.stage[s][1] = static_cast<int32_t>(r.bp[bp::kTevColor0 + 2 * s + 1]);
        out.stage[s][2] = static_cast<int32_t>(order.texmap | order.texcoord << 3 | uint32_t{order.enabled} << 6 |
                                               order.channel << 7);
        out.stage[s][3] = static_cast<int32_t>(bits(ksel, 4, 5) | bits(ksel, 9, 5) << 5);
        out.stage_ind[s][0] = static_cast<int32_t>(r.bp[bp::kIndCmd0 + s]);
    }
    for (uint32_t i = 0; i < 4; ++i) {
        const IndirectOrder order = indirect_order(r, i);
        const uint32_t scales = r.bp[i < 2 ? bp::kIndScale0 : bp::kIndScale1] >> (8 * (i % 2));
        out.ind_stage[i][0] = static_cast<int32_t>(order.texmap);
        out.ind_stage[i][1] = static_cast<int32_t>(order.texcoord);
        out.ind_stage[i][2] = static_cast<int32_t>(bits(scales, 0, 4));
        out.ind_stage[i][3] = static_cast<int32_t>(bits(scales, 4, 4));
    }
    indirect_matrices(r, out.ind_matrix);
    for (uint32_t t = 0; t < 8; ++t) {
        out.texcoord_scale[t][0] = static_cast<float>(bits(r.bp[bp::kSuSize0 + 2 * t], 0, 16) + 1);
        out.texcoord_scale[t][1] = static_cast<float>(bits(r.bp[bp::kSuSize0 + 2 * t + 1], 0, 16) + 1);
    }
    for (uint32_t t = 0; t < 4; ++t) {
        const uint32_t rg = r.bp[bp::kTevKSel0 + 2 * t], ba = r.bp[bp::kTevKSel0 + 2 * t + 1];
        out.swap[t][0] = static_cast<int32_t>(bits(rg, 0, 2));
        out.swap[t][1] = static_cast<int32_t>(bits(rg, 2, 2));
        out.swap[t][2] = static_cast<int32_t>(bits(ba, 0, 2));
        out.swap[t][3] = static_cast<int32_t>(bits(ba, 2, 2));
    }
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t ra = r.tev_color[2 * i], bg = r.tev_color[2 * i + 1];
        out.color[i][0] = sign_extend11(bits(ra, 0, 11));
        out.color[i][1] = sign_extend11(bits(bg, 12, 11));
        out.color[i][2] = sign_extend11(bits(bg, 0, 11));
        out.color[i][3] = sign_extend11(bits(ra, 12, 11));
        const uint32_t kra = r.tev_konst[2 * i], kbg = r.tev_konst[2 * i + 1];
        out.konst[i][0] = static_cast<int32_t>(bits(kra, 0, 8));
        out.konst[i][1] = static_cast<int32_t>(bits(kbg, 12, 8));
        out.konst[i][2] = static_cast<int32_t>(bits(kbg, 0, 8));
        out.konst[i][3] = static_cast<int32_t>(bits(kra, 12, 8));
    }

    out.fog[0] = fog_float(r.bp[bp::kFog0]);
    // Perspective fog: ze = a / (b_mag / 2^24 - z / 2^b_shift) for z in [0, 1], which is
    // the hardware's a * 2^24 / (b_mag - (z24 >> b_shift)).
    out.fog[1] = static_cast<float>(bits(r.bp[bp::kFog0 + 1], 0, 24)) / 16777216.0f;
    out.fog[2] = 1.0f / static_cast<float>(1u << bits(r.bp[bp::kFog0 + 2], 0, 5));
    out.fog[3] = fog_float(r.bp[bp::kFog0 + 3]);
    const uint32_t fog_color = r.bp[bp::kFogColor];
    out.fog_color[0] = static_cast<float>(bits(fog_color, 16, 8)) / 255.0f;
    out.fog_color[1] = static_cast<float>(bits(fog_color, 8, 8)) / 255.0f;
    out.fog_color[2] = static_cast<float>(bits(fog_color, 0, 8)) / 255.0f;
    out.fog_color[3] = static_cast<float>(bits(r.bp[bp::kFog0 + 3], 20, 1));
}

size_t PipelineStateHash::operator()(const PipelineState& s) const {
    uint8_t bytes[sizeof s];
    std::memcpy(bytes, &s, sizeof s);
    size_t hash = 0;
    for (const uint8_t byte : bytes) hash = hash * 131 + byte;
    return hash;
}

namespace {

// Whether the alpha compare passes whatever the alpha: both comparisons constant
// (never or always) and their combination true.
bool alpha_compare_always_passes(uint32_t compare) {
    const uint32_t func0 = bits(compare, 16, 3), func1 = bits(compare, 19, 3);
    auto constant = [](uint32_t func) { return func == 0 || func == 7; };
    const bool pass0 = func0 == 7, pass1 = func1 == 7;
    switch (bits(compare, 22, 2)) {
        case 0: return pass0 && pass1;
        case 1: return pass0 || pass1;
        case 2: return constant(func0) && constant(func1) && pass0 != pass1;
        default: return constant(func0) && constant(func1) && pass0 == pass1;
    }
}

}  // namespace

PipelineState pipeline_state(const Registers& r, bool lines_or_points, bool* skip) {
    PipelineState state;
    *skip = false;
    const uint32_t blend = r.bp[bp::kBlendMode];
    const uint32_t zmode = r.bp[bp::kZMode];
    const uint32_t pixel_format = bits(r.bp[bp::kPeControl], 0, 3);
    state.no_alpha = pixel_format != 1;

    state.write_mask = static_cast<uint8_t>((bits(blend, 3, 1) ? 0x7 : 0) | (bits(blend, 4, 1) ? 0x8 : 0));
    if (bits(blend, 0, 1)) {
        state.blend_enable = 1;
        state.subtract = static_cast<uint8_t>(bits(blend, 11, 1));
        state.src_factor = static_cast<uint8_t>(bits(blend, 8, 3));
        state.dst_factor = static_cast<uint8_t>(bits(blend, 5, 3));
        if (state.subtract) state.src_factor = state.dst_factor = 1;
    } else if (bits(blend, 1, 1)) {
        state.logic_op = static_cast<uint8_t>(bits(blend, 12, 4));
        state.logic_enable = state.logic_op != 3;  // copy is the same as no logic operation
        if (state.logic_op == 5) state.write_mask = 0;  // no-op
    }
    state.constant_alpha = static_cast<uint8_t>(bits(r.bp[bp::kConstantAlpha], 8, 1));
    state.ztex = bits(r.bp[bp::kZTexMode], 2, 2) != 0;
    state.alpha_test = !alpha_compare_always_passes(r.bp[bp::kAlphaCompare]);

    state.depth_test = static_cast<uint8_t>(bits(zmode, 0, 1));
    state.depth_write = static_cast<uint8_t>(state.depth_test && bits(zmode, 4, 1));
    state.depth_func = static_cast<uint8_t>(bits(zmode, 1, 3));

    const uint32_t cull = bits(r.bp[bp::kGenMode], 14, 2);  // hardware order: none, back, front, all
    if (!lines_or_points) {
        if (cull == 3) *skip = true;
        state.cull = static_cast<uint8_t>(cull == 3 ? 0 : cull);
    }
    if (state.write_mask == 0 && !state.depth_write) *skip = true;
    return state;
}

}  // namespace redshell::gx
