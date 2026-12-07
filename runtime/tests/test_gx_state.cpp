// GX state the renderer derives on the CPU: the TEV draw uniforms (fog, texcoord
// scales, indirect matrices, destination alpha), the fixed-function pipeline state,
// masked TEV register writes and the transform unit's lighting and emboss texgen.
#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

#include "gx/fifo.h"
#include "gx/tev.h"
#include "gx/xf.h"

using namespace redshell;
using namespace redshell::gx;

namespace {

void set_float(Registers& r, uint32_t address, float value) { r.xf_mem[address] = std::bit_cast<uint32_t>(value); }

// Identity position matrix 0 and normal matrix 0.
void identity_matrices(Registers& r) {
    for (int row = 0; row < 3; ++row) {
        set_float(r, 4 * row + row, 1.0f);
        set_float(r, xf::kNormalMatrices + 3 * row + row, 1.0f);
    }
}

class NullBackend : public Backend {
public:
    void draw(const Registers&, const DrawCall&) override {}
    void copy(const Registers&, uint32_t) override {}
    void invalidate_textures() override {}
};

}  // namespace

TEST(GxState, PerspectiveFogTakesTheBMagnitudeOver2To24) {
    Registers r;
    r.bp[bp::kFog0 + 1] = 0x40001A;
    r.bp[bp::kFog0 + 2] = 2;
    DrawUniforms u{};
    build_draw_uniforms(r, u);
    EXPECT_FLOAT_EQ(u.fog[1], 0x40001A / 16777216.0f);  // about 0.25, not 0.5 (2^23)
    EXPECT_FLOAT_EQ(u.fog[2], 0.25f);
}

TEST(GxState, TexcoordScalesComeFromTheSuSizeRegisters) {
    Registers r;
    r.bp[bp::kSuSize0] = 607;
    r.bp[bp::kSuSize0 + 1] = 455;
    r.bp[bp::kSuSize0 + 2 * 7] = 63;
    r.bp[bp::kSuSize0 + 2 * 7 + 1] = 1;
    DrawUniforms u{};
    build_draw_uniforms(r, u);
    EXPECT_EQ(u.texcoord_scale[0][0], 608.0f);
    EXPECT_EQ(u.texcoord_scale[0][1], 456.0f);
    EXPECT_EQ(u.texcoord_scale[7][0], 64.0f);
    EXPECT_EQ(u.texcoord_scale[7][1], 2.0f);
}

TEST(GxState, ConstantDestinationAlphaAppliesOnlyWithEfbAlpha) {
    Registers r;
    r.bp[bp::kConstantAlpha] = 1u << 8 | 0x40;
    r.bp[bp::kPeControl] = 1;  // RGBA6_Z24
    DrawUniforms u{};
    build_draw_uniforms(r, u);
    EXPECT_TRUE(u.config[2] & kFlagConstantAlpha);
    EXPECT_FALSE(u.config[2] & kFlagNoAlpha);
    EXPECT_EQ((u.config[2] >> 8) & 0xFF, 0x40);
    bool skip = false;
    EXPECT_TRUE(pipeline_state(r, false, &skip).constant_alpha);

    r.bp[bp::kPeControl] = 0;  // RGB8_Z24: no alpha to store
    build_draw_uniforms(r, u);
    EXPECT_TRUE(u.config[2] & kFlagNoAlpha);
    EXPECT_TRUE(pipeline_state(r, false, &skip).no_alpha);
}

TEST(GxState, IndirectMatricesAreColumnsOfSignedElevenBitValuesWithAScale) {
    Registers r;
    // Matrix 0 as a race's depth-of-field pass sets it: m01 = 0.5, scale exponent 16.
    r.bp[bp::kIndMatrix + 0] = 0x000000;
    r.bp[bp::kIndMatrix + 1] = 0x000200;
    r.bp[bp::kIndMatrix + 2] = 0x400000;
    // Matrix 1: m00 = -1 (0x400), m12 = 0.25 (0x100 in the high half).
    r.bp[bp::kIndMatrix + 3] = 0x000400;
    r.bp[bp::kIndMatrix + 5] = 0x100u << 11;
    r.bp[bp::kGenMode] = 1u << 16;     // one indirect stage
    r.bp[bp::kIndRef] = 3u | 5u << 3;    // indirect stage 0: map 3, coordinate 5
    DrawUniforms u{};
    build_draw_uniforms(r, u);
    EXPECT_EQ(u.ztex[0], 1);
    EXPECT_EQ(u.ind_stage[0][0], 3);
    EXPECT_EQ(u.ind_stage[0][1], 5);
    EXPECT_FLOAT_EQ(u.ind_matrix[0][0], 0.0f);
    EXPECT_FLOAT_EQ(u.ind_matrix[0][1], 0.5f);
    EXPECT_FLOAT_EQ(u.ind_matrix[0][3], 0.5f);  // 2^(16 - 17)
    EXPECT_FLOAT_EQ(u.ind_matrix[1][1], 0.0f);
    EXPECT_FLOAT_EQ(u.ind_matrix[2][0], -1.0f);
    EXPECT_FLOAT_EQ(u.ind_matrix[3][2], 0.25f);
    EXPECT_FLOAT_EQ(u.ind_matrix[2][3], std::ldexp(1.0f, -17));
}

TEST(GxState, ZTexturesAndLogicOpsReachThePipelineState) {
    Registers r;
    r.bp[bp::kZTexMode] = 2u | 2u << 2;  // 24-bit z texture replacing depth
    r.bp[bp::kZTexBias] = 0x10;
    r.bp[bp::kBlendMode] = 0x713E;       // logic op OR, color and alpha updates
    DrawUniforms u{};
    build_draw_uniforms(r, u);
    EXPECT_EQ(u.ztex[1], 2);
    EXPECT_EQ(u.ztex[2], 2);
    EXPECT_EQ(u.ztex[3], 0x10);
    bool skip = false;
    const PipelineState state = pipeline_state(r, false, &skip);
    EXPECT_FALSE(skip);
    EXPECT_TRUE(state.ztex);
    EXPECT_TRUE(state.logic_enable);
    EXPECT_EQ(state.logic_op, 7);  // OR
    EXPECT_EQ(state.blend_enable, 0);
}

TEST(GxState, CullModesFollowTheHardwareOrder) {
    Registers r;
    r.bp[bp::kBlendMode] = 0x18;  // color and alpha updates
    bool skip = false;
    const uint8_t expected[3] = {0, 1, 2};  // none, back, front
    for (uint32_t mode = 0; mode < 3; ++mode) {
        r.bp[bp::kGenMode] = mode << 14;
        EXPECT_EQ(pipeline_state(r, false, &skip).cull, expected[mode]);
        EXPECT_FALSE(skip);
    }
    r.bp[bp::kGenMode] = 3u << 14;  // all: nothing is drawn
    pipeline_state(r, false, &skip);
    EXPECT_TRUE(skip);
}

TEST(GxState, MaskedTevRegisterWritesKeepTheOtherBank) {
    Memory mem;
    NullBackend backend;
    CommandProcessor processor(mem, &backend);
    auto bp = [](std::vector<uint8_t>& s, uint8_t reg, uint32_t value) {
        const uint32_t word = uint32_t{reg} << 24 | (value & 0xFFFFFF);
        s.insert(s.end(), {0x61, uint8_t(word >> 24), uint8_t(word >> 16), uint8_t(word >> 8), uint8_t(word)});
    };
    std::vector<uint8_t> s;
    bp(s, bp::kTevRegister0, 0x012345);             // color register PREV RA
    bp(s, bp::kTevRegister0, 1u << 23 | 0x0AB0CD);  // konst 0 RA
    bp(s, 0xFE, 0x0007FF);                          // mask: the low 11 bits only
    bp(s, bp::kTevRegister0, 0x0000EE);             // bit 23 kept: still the konst bank
    ASSERT_EQ(processor.run(s), s.size());
    EXPECT_EQ(processor.regs().tev_konst[0], (1u << 23 | 0x0AB0CD) & ~0x7FFu | 0x0EE);
    EXPECT_EQ(processor.regs().tev_color[0], 0x012345u);
}

TEST(GxState, DiffuseLightingFacesTheLight) {
    Registers r;
    identity_matrices(r);
    r.xf[xf::kNumColors] = 1;
    // Material and ambient from registers, light 0, clamped diffuse.
    r.xf[xf::kColorControl0] = 1u << 1 | 1u << 2 | 2u << 7;
    r.xf[xf::kAlphaControl0] = 0;
    r.xf[xf::kMaterial0] = 0xFFFFFFFF;
    r.xf[xf::kAmbient0] = 0x000000FF;
    r.xf_mem[xf::kLights + 3] = 0xFFFFFFFF;
    set_float(r, xf::kLights + 4, 1.0f);  // no angle attenuation
    set_float(r, xf::kLights + 7, 1.0f);  // no distance attenuation
    set_float(r, xf::kLights + 10, 0.0f);
    set_float(r, xf::kLights + 11, 0.0f);
    set_float(r, xf::kLights + 12, 100.0f);  // in front of the vertex along +z

    VertexInput vertices[2] = {};
    vertices[0].normal[0][2] = 1.0f;   // facing the light
    vertices[1].normal[0][2] = -1.0f;  // facing away
    DrawCall call;
    call.attributes.normal = true;
    call.vertices = vertices;
    std::vector<OutputVertex> out;
    transform_vertices(r, call, out);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_NEAR(out[0].color[0][0], 1.0f, 1e-3f);
    EXPECT_NEAR(out[1].color[0][0], 0.0f, 1e-3f);
}

TEST(GxState, EmbossShiftsAnEarlierCoordinateTowardTheLight) {
    Registers r;
    identity_matrices(r);
    r.xf[xf::kNumTexGens] = 2;
    r.xf[xf::kTexGen0] = 5u << 7;                           // regular, from texcoord 0, matrix identity
    r.xf[xf::kTexGen0 + 1] = 1u << 4 | 0u << 12 | 0u << 15;  // emboss texcoord 0 by light 0
    set_float(r, xf::kLights + 10, 100.0f);                 // light far along +x
    // Texture matrix 0 (texgen 0 uses matrix index 0): identity 2x4.
    VertexInput vertex{};
    vertex.tex[0][0] = 0.25f;
    vertex.tex[0][1] = 0.5f;
    vertex.normal[0][2] = 1.0f;
    vertex.normal[1][0] = 1.0f;  // the second NBT vector (binormal T, for s): +x
    vertex.normal[2][1] = 1.0f;  // the third (binormal B, for t): +y
    DrawCall call;
    call.attributes.normal = true;
    call.attributes.nbt = true;
    call.vertices = {&vertex, 1};
    std::vector<OutputVertex> out;
    transform_vertices(r, call, out);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_NEAR(out[0].tex[0][0], 0.25f, 1e-5f);
    EXPECT_NEAR(out[0].tex[1][0], 0.25f + 1.0f, 1e-3f);  // the light lies along binormal T
    EXPECT_NEAR(out[0].tex[1][1], 0.5f, 1e-3f);

    // The normal matrix's scale carries through: the binormals are not renormalized.
    for (int row = 0; row < 3; ++row) set_float(r, xf::kNormalMatrices + 3 * row + row, 0.5f);
    out.clear();
    transform_vertices(r, call, out);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_NEAR(out[0].tex[1][0], 0.25f + 0.5f, 1e-3f);
}
