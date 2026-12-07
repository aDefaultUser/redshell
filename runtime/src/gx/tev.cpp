#include "gx/tev.h"

#include <bit>
#include <cmath>
#include <cstring>

namespace redshell::gx {
namespace {

int32_t sign_extend11(uint32_t value) { return static_cast<int32_t>(value << 21) >> 21; }

// The 20-bit float format of the fog registers: sign, 8-bit exponent, 11-bit mantissa.
float fog_float(uint32_t value) {
    return std::bit_cast<float>((bits(value, 19, 1) << 31) | (bits(value, 11, 8) << 23) | (bits(value, 0, 11) << 12));
}

}  // namespace

TevOrder tev_order(const Registers& r, uint32_t stage) {
    const uint32_t value = r.bp[bp::kTevOrder0 + stage / 2] >> (stage % 2 ? 12 : 0);
    return {bits(value, 0, 3), bits(value, 3, 3), bits(value, 7, 3), bits(value, 6, 1) != 0};
}

void build_draw_uniforms(const Registers& r, DrawUniforms& out) {
    std::memset(&out, 0, sizeof out);
    const uint32_t stages = tev_stages(r);
    const uint32_t pixel_format = bits(r.bp[bp::kPeControl], 0, 3);
    const uint32_t fog_select = bits(r.bp[bp::kFog0 + 3], 21, 3);
    out.config[0] = static_cast<int32_t>(stages);
    out.config[1] = static_cast<int32_t>(r.bp[bp::kAlphaCompare]);
    out.config[2] = pixel_format == 1 ? 0 : kFlagNoAlpha;  // only RGBA6_Z24 keeps alpha
    out.config[3] = static_cast<int32_t>(fog_select);

    for (uint32_t s = 0; s < 16; ++s) {
        const TevOrder order = tev_order(r, s);
        const uint32_t ksel = r.bp[bp::kTevKSel0 + s / 2] >> (s % 2 ? 10 : 0);
        out.stage[s][0] = static_cast<int32_t>(r.bp[bp::kTevColor0 + 2 * s]);
        out.stage[s][1] = static_cast<int32_t>(r.bp[bp::kTevColor0 + 2 * s + 1]);
        out.stage[s][2] = static_cast<int32_t>(order.texmap | order.texcoord << 3 | uint32_t{order.enabled} << 6 |
                                               order.channel << 7);
        out.stage[s][3] = static_cast<int32_t>(bits(ksel, 4, 5) | bits(ksel, 9, 5) << 5);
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
    out.fog[1] = static_cast<float>(bits(r.bp[bp::kFog0 + 1], 0, 24)) / 8388638.0f;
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
        // Logic ops without a logicOp-capable device: the common ones map onto blending.
        switch (bits(blend, 12, 4)) {
            case 0:  // clear
                state.blend_enable = 1, state.src_factor = 0, state.dst_factor = 0;
                break;
            case 5:  // no-op
                state.write_mask = 0;
                break;
            default:  // copy and the rest
                break;
        }
    }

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
