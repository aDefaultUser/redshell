// End to end on the GPU: a GX command stream (an orthographic camera, one TEV stage
// passing the vertex color through and a quad) is executed by the Vulkan renderer
// headlessly and the EFB is read back. Skipped without a usable Vulkan driver.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "gx/fifo.h"
#include "gx/texture.h"
#include "gx/vk_renderer.h"
#include "gx/xf.h"
#include "redshell/vk_host.h"

using namespace redshell;
using namespace redshell::gx;

namespace {

class Stream {
public:
    void u8(uint8_t v) { bytes.push_back(v); }
    void u16(uint16_t v) {
        u8(static_cast<uint8_t>(v >> 8));
        u8(static_cast<uint8_t>(v));
    }
    void u32(uint32_t v) {
        u16(static_cast<uint16_t>(v >> 16));
        u16(static_cast<uint16_t>(v));
    }
    void cp(uint8_t reg, uint32_t value) {
        u8(0x08);
        u8(reg);
        u32(value);
    }
    void bp(uint8_t reg, uint32_t value) {
        u8(0x61);
        u32(uint32_t{reg} << 24 | (value & 0xFFFFFF));
    }
    void xf(uint16_t address, std::initializer_list<float> values) {
        u8(0x10);
        u16(static_cast<uint16_t>(values.size() - 1));
        u16(address);
        for (float v : values) u32(std::bit_cast<uint32_t>(v));
    }
    void xf_reg(uint32_t reg, uint32_t value) {
        u8(0x10);
        u16(0);
        u16(static_cast<uint16_t>(xf::kRegBase + reg));
        u32(value);
    }

    std::vector<uint8_t> bytes;
};

// GXSetViewport(0, 0, 640, 528, 0, 1), GXOrtho(1, -1, -1, 1, 0, 1), identity model view,
// vertex color 0 straight to the output through one TEV stage, no blending or depth.
void setup(Stream& s) {
    s.xf(xf::kRegBase + xf::kViewport, {320, -264, 16777215, 342 + 320, 342 + 264, 16777215});
    s.xf(xf::kRegBase + xf::kProjection, {1, 0, 1, 0, -1, -1});
    s.xf_reg(xf::kProjection + 6, 1);  // orthographic
    s.xf(0, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});
    s.xf_reg(xf::kNumColors, 1);
    s.xf_reg(xf::kColorControl0, 1);  // material from the vertex, no lighting
    s.xf_reg(xf::kAlphaControl0, 1);
    s.xf_reg(xf::kNumTexGens, 0);

    s.bp(bp::kGenMode, 1u << 4);  // one color channel, one TEV stage, no culling
    s.bp(bp::kScissorTopLeft, 342u << 12 | 342u);
    s.bp(bp::kScissorBottomRight, (342u + 639) << 12 | (342u + 527));
    s.bp(bp::kScissorOffset, 171u | 171u << 10);
    s.bp(bp::kTevOrder0, 0);  // stage 0: no texture, color channel 0
    s.bp(0xC0, 0x8FFFA);      // color: d = rasterized color, clamped
    s.bp(0xC1, 0x8FFD0);      // alpha: d = rasterized alpha, clamped
    s.bp(0xF6, 0x4);          // swap table 0 is the identity
    s.bp(0xF7, 0xE);
    s.bp(bp::kAlphaCompare, 7u << 16 | 7u << 19);  // always pass
    s.bp(bp::kZMode, 0);
    s.bp(bp::kBlendMode, 0x18);  // color and alpha updates, no blending
    s.bp(bp::kPeControl, 1);     // RGBA6_Z24 keeps alpha
}

// A full-height quad from x0 to x1 at depth `z` (0 is the near plane, -1 the far one).
void quad(Stream& s, float x0, float x1, uint32_t rgba, float z = 0.0f) {
    s.cp(cp::kVcdLo, 1u << 9 | 1u << 13);                    // position and color 0, direct
    s.cp(cp::kVatA, 1u | 4u << 1 | 1u << 13 | 5u << 14);     // float xyz, RGBA8888
    s.u8(0x80);                                              // quads, VAT 0
    s.u16(4);
    const float corners[4][2] = {{x0, 1}, {x1, 1}, {x1, -1}, {x0, -1}};
    for (const auto& c : corners) {
        for (float v : {c[0], c[1], z}) s.u32(std::bit_cast<uint32_t>(v));
        s.u32(rgba);
    }
}

// Texture map 0: a `width` x `height` RGBA8 texture at `address`, clamped and point
// sampled, looked up by TEV stage 0 through texgen 0 (from the position).
void texture_stage(Stream& s, uint32_t address, uint32_t width, uint32_t height) {
    s.xf_reg(xf::kNumTexGens, 1);
    s.xf_reg(xf::kTexGen0, 0);  // regular, from the position, matrix 0 (identity)
    s.bp(bp::kGenMode, 1u | 1u << 4);
    s.bp(bp::kTevOrder0, 1u << 6);  // map 0, coordinate 0, enabled, color channel 0
    s.bp(bp::kTexMode0, 0);
    s.bp(bp::kTexMode1, 0);
    s.bp(bp::kTexImage0, (width - 1) | (height - 1) << 10 | 6u << 20);
    s.bp(bp::kTexImage3, address >> 5);
}

// A full-width band from y0 down to y1 (1 is the top, -1 the bottom) at depth `z`.
void band(Stream& s, float y0, float y1, uint32_t rgba, float z = 0.0f) {
    s.cp(cp::kVcdLo, 1u << 9 | 1u << 13);
    s.cp(cp::kVatA, 1u | 4u << 1 | 1u << 13 | 5u << 14);
    s.u8(0x80);
    s.u16(4);
    const float corners[4][2] = {{-1, y0}, {1, y0}, {1, y1}, {-1, y1}};
    for (const auto& c : corners) {
        for (float v : {c[0], c[1], z}) s.u32(std::bit_cast<uint32_t>(v));
        s.u32(rgba);
    }
}

// Fills a 4x4 RGBA8 texture tile with one texel: AR pairs, then GB pairs.
void solid_rgba8_tile(Memory& mem, uint32_t address, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (uint32_t i = 0; i < 16; ++i) {
        mem.write8(address + 2 * i, a);
        mem.write8(address + 2 * i + 1, r);
        mem.write8(address + 32 + 2 * i, g);
        mem.write8(address + 32 + 2 * i + 1, b);
    }
}

// The clip-space y of the top of GX line `line` (of 528).
float line_y(uint32_t line) { return 1.0f - 2.0f * static_cast<float>(line) / kEfbHeight; }

// BP 0x52 for a texture copy in copy format `format`.
uint32_t texture_copy(uint32_t format, bool intensity = false) {
    return (format & 7) << 4 | (format >> 3) << 3 | (intensity ? 1u << 15 : 0);
}

uint32_t efb_pixel(const std::vector<uint8_t>& rgba, uint32_t x, uint32_t y, uint32_t width = kEfbWidth) {
    const size_t i = (size_t{y} * width + x) * 4;
    return uint32_t{rgba[i]} << 24 | uint32_t{rgba[i + 1]} << 16 | uint32_t{rgba[i + 2]} << 8 | rgba[i + 3];
}

}  // namespace

TEST(GxRender, DrawsAVertexColoredQuadIntoTheEfb) {
    VkHost host;
    std::string error;
    if (!host.init({.headless = true}, &error)) GTEST_SKIP() << "no usable Vulkan driver: " << error;
    Memory mem;
    VkRenderer renderer(host, mem);
    ASSERT_TRUE(renderer.init(&error)) << error;
    CommandProcessor processor(mem, &renderer);

    Stream s;
    setup(s);
    quad(s, -1.0f, 0.0f, 0xFF8000FF);  // left half, orange
    ASSERT_EQ(processor.run(s.bytes), s.bytes.size());
    EXPECT_EQ(renderer.stats().draws, 1u);
    EXPECT_EQ(renderer.stats().triangles, 2u);

    std::vector<uint8_t> efb;
    ASSERT_TRUE(renderer.read_efb(efb, &error)) << error;
    ASSERT_EQ(efb.size(), size_t{kEfbWidth} * kEfbHeight * 4);
    EXPECT_EQ(efb_pixel(efb, 10, 10), 0xFF8000FFu);
    EXPECT_EQ(efb_pixel(efb, 319, 527), 0xFF8000FFu);
    EXPECT_NE(efb_pixel(efb, 321, 264), 0xFF8000FFu);
    EXPECT_NE(efb_pixel(efb, 630, 10), 0xFF8000FFu);

    // A display copy of the whole EFB becomes the frame the host presents.
    Stream copy;
    copy.bp(bp::kCopySource, 0);
    copy.bp(bp::kCopySize, (kEfbWidth - 1) | (kEfbHeight - 1) << 10);
    copy.bp(bp::kCopyYScale, 256);
    copy.bp(bp::kCopyExecute, 1u << 14);
    ASSERT_EQ(processor.run(copy.bytes), copy.bytes.size());
    EXPECT_EQ(renderer.stats().display_copies, 1u);
    const auto submits = renderer.stats().submits;
    std::vector<uint8_t> frame, repeat;
    ASSERT_TRUE(renderer.read_display(frame, &error)) << error;
    ASSERT_TRUE(renderer.read_display(repeat, &error)) << error;
    EXPECT_EQ(frame, repeat);
    EXPECT_EQ(renderer.stats().submits, submits);
    ASSERT_EQ(renderer.display_width(), kEfbWidth);
    ASSERT_EQ(frame.size(), size_t{renderer.display_width()} * renderer.display_height() * 4);
    EXPECT_EQ(frame[(100 * kEfbWidth + 100) * 4 + 0], 0xFF);
    EXPECT_EQ(frame[(100 * kEfbWidth + 100) * 4 + 1], 0x80);
    EXPECT_EQ(frame[(100 * kEfbWidth + 100) * 4 + 2], 0x00);
}

// A headless renderer and command processor for the tests below, under the validation
// layer when it is installed: then no test may provoke a single validation error.
class GxGpu : public ::testing::Test {
protected:
    void SetUp() override {
        std::string error;
        if (!host.init({.headless = true, .validation = true}, &error) && !host.init({.headless = true}, &error)) {
            GTEST_SKIP() << "no usable Vulkan driver: " << error;
        }
        rebuild(1);
    }
    // A fresh renderer at internal resolution `scale`.
    void rebuild(uint32_t scale, const RenderOptions& options = {}) {
        processor.reset();
        if (renderer) renderer->flush();
        renderer = std::make_unique<VkRenderer>(host, mem, scale, options);
        std::string error;
        ASSERT_TRUE(renderer->init(&error)) << error;
        processor = std::make_unique<CommandProcessor>(mem, renderer.get());
    }
    void TearDown() override {
        if (renderer) renderer->flush();
        processor.reset();
        renderer.reset();
        EXPECT_EQ(host.validation_errors(), 0u);
    }
    void run(const Stream& s) { ASSERT_EQ(processor->run(s.bytes), s.bytes.size()); }
    // The EFB pixel at (x, y) in target pixels.
    uint32_t pixel(uint32_t x, uint32_t y) {
        std::vector<uint8_t> efb;
        std::string error;
        EXPECT_TRUE(renderer->read_efb(efb, &error)) << error;
        EXPECT_EQ(efb.size(), size_t{renderer->efb_width()} * renderer->efb_height() * 4);
        return efb.empty() ? 0 : efb_pixel(efb, x, y, renderer->efb_width());
    }
    uint32_t display_pixel(uint32_t x, uint32_t y) {
        std::vector<uint8_t> frame;
        std::string error;
        EXPECT_TRUE(renderer->read_display(frame, &error)) << error;
        return frame.empty() ? 0 : efb_pixel(frame, x, y, renderer->display_width());
    }
    // A display copy of the whole EFB that clears it to `rgba` (black) and depth `z` (far),
    // or (`clear_depth` false) leaves the depth alone, or (`clear` false) clears nothing.
    static void display_copy(Stream& s, bool clear_depth = true, bool clear = true, uint32_t rgba = 0,
                             uint32_t z = 0xFFFFFF) {
        s.bp(bp::kClearAR, (rgba & 0xFF) << 8 | rgba >> 24);
        s.bp(bp::kClearGB, (rgba >> 16 & 0xFF) << 8 | (rgba >> 8 & 0xFF));
        s.bp(bp::kClearZ, z);
        s.bp(bp::kBlendMode, 0x18);
        s.bp(bp::kZMode, clear_depth ? 1u << 4 : 0);
        s.bp(bp::kCopySource, 0);
        s.bp(bp::kCopySize, (kEfbWidth - 1) | (kEfbHeight - 1) << 10);
        s.bp(bp::kCopyYScale, 256);
        s.bp(bp::kCopyExecute, 1u << 14 | (clear ? 1u << 11 : 0));
        s.bp(bp::kZMode, 0);
    }
    // An EFB-to-texture copy of the top-left 64x64 that clears what the masks allow.
    static void copy_and_clear(Stream& s) {
        s.bp(bp::kCopySource, 0);
        s.bp(bp::kCopySize, 63 | 63u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, 6u << 4 | 1u << 11);
    }
    // Cross a cache sweep (every 64 submissions) after the 600-submission lifetime.
    void age_textures() {
        for (int i = 0; i < 600 + 64; ++i) renderer->flush();
    }

    VkHost host;
    Memory mem;
    std::unique_ptr<VkRenderer> renderer;
    std::unique_ptr<CommandProcessor> processor;
};

TEST_F(GxGpu, ConstantDestinationAlphaReplacesTheStoredAlpha) {
    Stream s;
    setup(s);
    s.bp(bp::kConstantAlpha, 1u << 8 | 0x40);
    quad(s, -1.0f, 1.0f, 0xFF8000FF);
    run(s);
    EXPECT_EQ(pixel(100, 100), 0xFF800040u);
}

TEST_F(GxGpu, CopyClearsHonorTheColorAndAlphaUpdateMasks) {
    Stream s;
    setup(s);
    s.bp(bp::kClearAR, 0x20u << 8 | 0x11);  // alpha 0x20, red 0x11
    s.bp(bp::kClearGB, 0x22u << 8 | 0x33);
    quad(s, -1.0f, 1.0f, 0xFF8000FF);
    s.bp(bp::kBlendMode, 0x10);  // alpha updates only
    copy_and_clear(s);
    run(s);
    EXPECT_EQ(pixel(10, 10), 0xFF800020u);    // only alpha cleared
    EXPECT_EQ(pixel(100, 100), 0xFF8000FFu);  // outside the copied rectangle

    Stream color;
    color.bp(bp::kBlendMode, 0x08);  // color updates only
    copy_and_clear(color);
    run(color);
    EXPECT_EQ(pixel(10, 10), 0x11223320u);

    Stream neither;
    setup(neither);
    quad(neither, -1.0f, 1.0f, 0xFF8000FF);
    neither.bp(bp::kBlendMode, 0x00);
    copy_and_clear(neither);
    run(neither);
    EXPECT_EQ(pixel(10, 10), 0xFF8000FFu);
}

TEST_F(GxGpu, DepthOnlyClearsLeaveAnAlphalessEfbAlone) {
    Stream s;
    setup(s);
    s.bp(bp::kPeControl, 0);  // RGB8_Z24: no alpha to keep
    s.bp(bp::kClearAR, 0x20u << 8 | 0x11);
    s.bp(bp::kClearGB, 0x22u << 8 | 0x33);
    quad(s, -1.0f, 1.0f, 0xFF8000FF);
    s.bp(bp::kBlendMode, 0x00);  // neither color nor alpha updates
    s.bp(bp::kZMode, 1u << 4);   // depth updates only
    copy_and_clear(s);
    run(s);
    EXPECT_EQ(pixel(10, 10), 0xFF8000FFu);

    Stream color;
    color.bp(bp::kBlendMode, 0x08);  // color updates: the alpha goes with them
    copy_and_clear(color);
    run(color);
    EXPECT_EQ(pixel(10, 10), 0x112233FFu);
}

TEST_F(GxGpu, Z24X8CopiesKeepTheDepthInRedGreenBlue) {
    // Clear the depth, copy it as Z24X8 and draw that texture's color.
    Stream s;
    setup(s);
    s.bp(bp::kClearZ, 0x123456);
    s.bp(bp::kZMode, 1u << 4);
    copy_and_clear(s);
    s.bp(bp::kPeControl, 3);  // Z24: copies read the depth buffer
    s.bp(bp::kCopySource, 0);
    s.bp(bp::kCopySize, 63 | 63u << 10);
    s.bp(bp::kCopyDest, 0x00200000 >> 5);
    s.bp(bp::kCopyExecute, 6u << 4);  // Z24X8
    s.bp(bp::kPeControl, 1);
    s.bp(bp::kZMode, 0);
    texture_stage(s, 0x00200000, 64, 64);
    s.bp(0xC0, 0x8FFF8);  // color: d = texture color
    s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
    quad(s, -1.0f, 1.0f, 0xFFFFFFFF);
    run(s);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 1u);
    EXPECT_EQ(pixel(10, 10), 0x123456FFu);  // r = Z[23:16], g = Z[15:8], b = Z[7:0], a = 255
}

TEST_F(GxGpu, ZTexturesUseTheTexelBeforeTheSwapTable) {
    // A 24-bit z texture of 0x800000 (depth 0.5) through a swap table that would turn
    // its red into blue (zero) if the z texture read the swapped texel.
    solid_rgba8_tile(mem, 0x00300000, 0x80, 0x00, 0x00, 0x00);
    Stream s;
    setup(s);
    texture_stage(s, 0x00300000, 4, 4);
    s.bp(0xF8, 2u | 2u << 2);  // swap table 1: r, g <- b
    s.bp(0xF9, 2u | 3u << 2);  //               b <- b, a <- a
    s.bp(0xC1, 0x8FFD0 | 1u << 2);  // stage 0 looks up through swap table 1
    s.bp(bp::kZTexMode, 2u | 2u << 2);  // 24-bit, replacing the depth
    s.bp(bp::kZMode, 1u | 7u << 1 | 1u << 4);  // always pass, update
    quad(s, -1.0f, 1.0f, 0xFF0000FF);

    // Depth 0.25 passes LESS only against the unswapped 0.5.
    s.bp(bp::kZTexMode, 0);
    s.bp(bp::kTevOrder0, 0);
    s.bp(bp::kZMode, 1u | 1u << 1 | 1u << 4);
    quad(s, -1.0f, 1.0f, 0x00FF00FF, -0.25f);
    run(s);
    EXPECT_EQ(pixel(100, 100), 0x00FF00FFu);
}

TEST_F(GxGpu, BumpAlphaComesFromTheLowBitsOfTheIndirectTexel) {
    solid_rgba8_tile(mem, 0x00300000, 0x00, 0x00, 0x00, 0xAB);  // s (alpha) = 0b10101011
    Stream s;
    setup(s);
    texture_stage(s, 0x00300000, 4, 4);
    s.bp(bp::kGenMode, 1u | 1u << 4 | 1u << 16);  // one indirect stage
    s.bp(bp::kIndRef, 0);                          // indirect stage 0: map 0, coordinate 0
    s.bp(bp::kTevOrder0, 5u << 7);                 // no texture; bump alpha as the rasterized color
    s.bp(bp::kIndCmd0, 1u << 2 | 1u << 7);         // ITF_5, bump alpha from s, no matrix
    quad(s, -1.0f, 0.0f, 0xFFFFFFFF);
    s.bp(bp::kIndCmd0, 0u << 2 | 1u << 7);  // ITF_8: the whole byte, top five bits
    quad(s, 0.0f, 1.0f, 0xFFFFFFFF);
    run(s);
    EXPECT_EQ(pixel(100, 100) >> 8, 0x606060u);  // the low three bits moved up: 0b011 << 5
    EXPECT_EQ(pixel(500, 100) >> 8, 0xA8A8A8u);
}

TEST_F(GxGpu, CullingKeepsClockwiseFrontFaces) {
    Stream s;
    setup(s);
    s.bp(bp::kGenMode, 1u << 4 | 1u << 14);  // cull back faces
    quad(s, -1.0f, 0.0f, 0xFF0000FF);     // clockwise on screen: front facing
    s.bp(bp::kGenMode, 1u << 4 | 2u << 14);  // cull front faces
    quad(s, 0.0f, 1.0f, 0x00FF00FF);
    run(s);
    EXPECT_EQ(pixel(100, 100), 0xFF0000FFu);
    EXPECT_NE(pixel(500, 100), 0x00FF00FFu);
}

TEST_F(GxGpu, LogicOperationsCombineWithTheEfb) {
    if (!host.logic_op()) GTEST_SKIP() << "the device has no logicOp feature";
    Stream s;
    setup(s);
    quad(s, -1.0f, 1.0f, 0xFF0000FF);
    s.bp(bp::kBlendMode, 7u << 12 | 1u << 1 | 0x18);  // OR
    quad(s, -1.0f, 1.0f, 0x0000F00F);
    run(s);
    EXPECT_EQ(pixel(100, 100), 0xFF00F0FFu);
}

TEST_F(GxGpu, SwitchingPixelFormatsReinterpretsTheEfbBits) {
    Stream s;
    setup(s);
    s.bp(bp::kPeControl, 0);           // RGB8_Z24
    quad(s, -1.0f, 1.0f, 0x000100FF);  // bits 0x000100
    s.bp(bp::kPeControl, 1);           // RGBA6_Z24 reads them as r 0, g 0, b 4, a 0
    s.bp(bp::kCopySource, 0);
    s.bp(bp::kCopySize, 63 | 63u << 10);
    s.bp(bp::kCopyDest, 0x00100000 >> 5);
    s.bp(bp::kCopyExecute, 6u << 4);  // any copy syncs the format; no clear
    run(s);
    EXPECT_EQ(pixel(10, 10), 0x00001000u);  // 6-bit 4 expands to 16

    Stream back;
    back.bp(bp::kPeControl, 0);
    back.bp(bp::kCopyExecute, 6u << 4);
    run(back);
    EXPECT_EQ(pixel(10, 10), 0x000100FFu);
    EXPECT_EQ(renderer->stats().format_changes, 2u);
}

TEST_F(GxGpu, ScaledEfbsRenderEveryGxPixelAsAScaleSquare) {
    for (const uint32_t scale : {2u, 3u}) {
        rebuild(scale);
        ASSERT_EQ(renderer->efb_width(), kEfbWidth * scale);
        ASSERT_EQ(renderer->efb_height(), kEfbHeight * scale);
        Stream s;
        setup(s);
        quad(s, -1.0f, 0.0f, 0xFF8000FF);  // GX pixels 0-319
        run(s);
        EXPECT_EQ(pixel(0, 0), 0xFF8000FFu);
        EXPECT_EQ(pixel(320 * scale - 1, 528 * scale - 1), 0xFF8000FFu);
        EXPECT_EQ(pixel(320 * scale, 264 * scale), 0x000000FFu);

        // The display copy keeps the full resolution.
        Stream copy;
        display_copy(copy);
        run(copy);
        ASSERT_EQ(renderer->display_width(), kEfbWidth * scale);
        ASSERT_EQ(renderer->display_height(), kEfbHeight * scale);
        EXPECT_EQ(display_pixel(320 * scale - 1, 100 * scale), 0xFF8000FFu);
        EXPECT_EQ(display_pixel(320 * scale, 100 * scale), 0x000000FFu);
        EXPECT_EQ(pixel(10, 10), 0x00000000u);  // cleared by the copy
    }
}

TEST_F(GxGpu, ScaledScissorsCopiesAndMaskedClearsCoverWholeGxPixels) {
    rebuild(2);
    Stream s;
    setup(s);
    s.bp(bp::kClearAR, 0x20u << 8 | 0x11);
    s.bp(bp::kClearGB, 0x22u << 8 | 0x33);
    s.bp(bp::kScissorBottomRight, (342u + 99) << 12 | (342u + 527));  // GX columns 0-99
    quad(s, -1.0f, 1.0f, 0xFF8000FF);
    s.bp(bp::kBlendMode, 0x10);  // alpha updates only
    copy_and_clear(s);           // GX pixels 0-63
    run(s);
    EXPECT_EQ(pixel(127, 127), 0xFF800020u);  // only alpha cleared, to the last scaled pixel
    EXPECT_EQ(pixel(128, 10), 0xFF8000FFu);   // outside the copied rectangle
    EXPECT_EQ(pixel(199, 10), 0xFF8000FFu);
    EXPECT_EQ(pixel(200, 10), 0x000000FFu);   // outside the scissor: the initial black

    // The texture copy samples back at full resolution: draw it over the whole EFB.
    Stream sample;
    setup(sample);
    texture_stage(sample, 0x00100000, 64, 64);
    sample.bp(0xC0, 0x8FFF8);  // color: d = texture color
    sample.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
    quad(sample, -1.0f, 1.0f, 0xFFFFFFFF);
    run(sample);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 1u);
    EXPECT_EQ(pixel(10, 10), 0xFF8000FFu);  // the copy, taken before the clear
}

// A perspective quad 2 units wide, 10 units in front of the camera at x = `x`, with a
// projection that maps it 64 GX pixels wide, centered at 320 + 32 * x.
void perspective_quad(Stream& s, float x, uint32_t rgba) {
    s.xf(xf::kRegBase + xf::kProjection, {1.0f, 0.0f, 1.0f, 0.0f, -1.0f / 99.0f, -100.0f / 99.0f});
    s.xf_reg(xf::kProjection + 6, 0);
    s.xf(0, {1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, -10});
    quad(s, -1.0f, 1.0f, rgba);
}

TEST_F(GxGpu, InterpolatedFramesMovePerspectiveDrawsAndKeepOrthographicOnes) {
    for (const uint32_t scale : {1u, 2u}) {
        rebuild(scale);
        renderer->set_interpolation(true);
        const uint32_t k = scale;
        // Frame 1 starts the recording; frames 2 and 3 move the quad from x = -2 to +2.
        for (const float x : {0.0f, -2.0f, 2.0f}) {
            Stream s;
            setup(s);
            perspective_quad(s, x, 0xFF0000FF);
            setup(s);  // an orthographic HUD bar along the top: GX lines 0-26
            s.xf(xf::kRegBase + xf::kViewport, {320, -264, 16777215, 342 + 320, 342 + 264, 16777215});
            for (float y : {0.9f}) {
                s.cp(cp::kVcdLo, 1u << 9 | 1u << 13);
                s.cp(cp::kVatA, 1u | 4u << 1 | 1u << 13 | 5u << 14);
                s.u8(0x80);
                s.u16(4);
                const float corners[4][2] = {{-1, 1}, {1, 1}, {1, y}, {-1, y}};
                for (const auto& c : corners) {
                    for (float v : {c[0], c[1], 0.0f}) s.u32(std::bit_cast<uint32_t>(v));
                    s.u32(0x00FF00FF);
                }
            }
            display_copy(s);
            run(s);
        }
        EXPECT_EQ(renderer->recorded_frames(), 2u);
        EXPECT_EQ(display_pixel(384 * k, 264 * k), 0xFF0000FFu);  // the newest frame: centered at 384

        ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
        EXPECT_EQ(renderer->stats().interpolated_draws, 1u);  // the quad, not the HUD
        EXPECT_EQ(display_pixel(320 * k, 264 * k), 0xFF0000FFu);  // halfway: 288-351
        EXPECT_EQ(display_pixel(286 * k, 264 * k), 0x000000FFu);
        EXPECT_EQ(display_pixel(354 * k, 264 * k), 0x000000FFu);
        EXPECT_EQ(display_pixel(384 * k, 10 * k), 0x00FF00FFu);   // the HUD stays put

        ASSERT_EQ(renderer->render_interpolated(1.0f), VkRenderer::Interpolated::Rendered);
        EXPECT_EQ(display_pixel(320 * k, 264 * k), 0x000000FFu);
        EXPECT_EQ(display_pixel(384 * k, 264 * k), 0xFF0000FFu);
        // Back at the newest frame, there is nothing left to redraw.
        EXPECT_EQ(renderer->render_interpolated(1.0f), VkRenderer::Interpolated::Unchanged);
    }
}

// Each frame copies the GX pixels 304-335 x 248-279 into a texture and shows that in a
// strip along the left edge (GX columns 0-159): red while the moving quad covers the
// copied square, which it does halfway between the last two frames.
TEST_F(GxGpu, InterpolatedFramesRefreshTheirEfbCopies) {
    rebuild(2);
    renderer->set_interpolation(true);
    constexpr uint32_t k = 2;
    for (const float x : {0.0f, -2.0f, 2.0f}) {
        Stream s;
        setup(s);
        perspective_quad(s, x, 0xFF0000FF);
        s.bp(bp::kCopySource, 304u | 248u << 10);
        s.bp(bp::kCopySize, 31u | 31u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, 6u << 4);  // RGBA8 texture copy, no clear
        setup(s);
        texture_stage(s, 0x00100000, 32, 32);
        s.bp(0xC0, 0x8FFF8);  // color: d = texture color
        s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
        quad(s, -1.0f, -0.5f, 0xFFFFFFFF);
        display_copy(s);
        run(s);
    }
    ASSERT_EQ(renderer->recorded_frames(), 2u);
    ASSERT_EQ(renderer->stats().efb_copies, 3u);
    EXPECT_EQ(display_pixel(40 * k, 264 * k) >> 8, 0x000000u);  // the newest frame: quad at 352-415

    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(320 * k, 264 * k) >> 8, 0xFF0000u);  // the quad, halfway
    EXPECT_EQ(display_pixel(40 * k, 264 * k) >> 8, 0xFF0000u);   // the copy, refreshed from it
    EXPECT_EQ(renderer->stats().efb_copies, 3u);                 // in place: no new copy

    ASSERT_EQ(renderer->render_interpolated(1.0f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(40 * k, 264 * k) >> 8, 0x000000u);
}

// A copy that only the next frame samples (feedback) keeps the frame as the game drew it:
// replays of the frame that made it must not leave an in-between pose behind.
TEST_F(GxGpu, InterpolatedFramesLeaveCopiesForLaterFramesAsDrawn) {
    renderer->set_interpolation(true);
    auto copy_square = [](Stream& s) {
        s.bp(bp::kCopySource, 304u | 248u << 10);
        s.bp(bp::kCopySize, 31u | 31u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, 6u << 4);  // RGBA8 texture copy, no clear
    };
    for (const float x : {0.0f, -2.0f, 2.0f}) {
        Stream s;
        setup(s);
        perspective_quad(s, x, 0xFF0000FF);
        copy_square(s);
        display_copy(s);
        run(s);
    }
    // Halfway, the quad covers the copied square; the newest frame's copy did not.
    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(320, 264) >> 8, 0xFF0000u);

    // The next frame shows the copy in a strip along the left edge.
    Stream s;
    setup(s);
    texture_stage(s, 0x00100000, 32, 32);
    s.bp(0xC0, 0x8FFF8);  // color: d = texture color
    s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
    quad(s, -1.0f, -0.5f, 0xFFFFFFFF);
    display_copy(s);
    run(s);
    EXPECT_EQ(display_pixel(40, 264) >> 8, 0x000000u);
}

// A frame copies the square to a texture, shows it, then copies a green square to the
// same destination for the next frame. Replays redo the first copy into a target of
// their own, so the next frame still finds green there, not the in-between pose.
TEST_F(GxGpu, InterpolatedFramesRedoLaterCopiesToARefreshedDestination) {
    renderer->set_interpolation(true);
    auto copy_square = [](Stream& s) {
        s.bp(bp::kCopySource, 304u | 248u << 10);
        s.bp(bp::kCopySize, 31u | 31u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, 6u << 4);  // RGBA8 texture copy, no clear
    };
    auto show_copy = [](Stream& s) {
        setup(s);
        texture_stage(s, 0x00100000, 32, 32);
        s.bp(0xC0, 0x8FFF8);  // color: d = texture color
        s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
        quad(s, -1.0f, -0.5f, 0xFFFFFFFF);
    };
    for (const float x : {0.0f, -2.0f, 2.0f}) {
        Stream s;
        setup(s);
        perspective_quad(s, x, 0xFF0000FF);
        copy_square(s);
        show_copy(s);
        setup(s);
        quad(s, -0.1f, 0.1f, 0x00FF00FF);  // GX columns 288-351, over the copied square
        copy_square(s);
        display_copy(s);
        run(s);
    }
    ASSERT_EQ(renderer->stats().efb_copies, 6u);
    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(40, 264) >> 8, 0xFF0000u);  // the first copy, refreshed halfway
    EXPECT_EQ(renderer->stats().efb_copies, 6u);

    Stream s;
    show_copy(s);
    display_copy(s);
    run(s);
    EXPECT_EQ(display_pixel(40, 264) >> 8, 0x00FF00u);
}

// A frame samples a texture copy the frame before it made, and the next frame copies
// green to the same place before a replay of the first: the replay still samples red.
TEST_F(GxGpu, ReplaysSampleCopiesOfEarlierFramesAsTheyWere) {
    renderer->set_interpolation(true);
    auto copy_square = [](Stream& s) {
        s.bp(bp::kCopySource, 304u | 248u << 10);
        s.bp(bp::kCopySize, 31u | 31u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, 6u << 4);  // RGBA8 texture copy, no clear
    };
    auto show_copy = [](Stream& s) {
        setup(s);
        texture_stage(s, 0x00100000, 32, 32);
        s.bp(0xC0, 0x8FFF8);  // color: d = texture color
        s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
        quad(s, -1.0f, -0.5f, 0xFFFFFFFF);
    };
    Stream s;
    display_copy(s);  // starts the recording
    setup(s);
    perspective_quad(s, -2.0f, 0x0000FFFF);
    setup(s);
    quad(s, -0.1f, 0.1f, 0xFF0000FF);  // GX columns 288-351, over the copied square
    copy_square(s);
    display_copy(s);
    setup(s);
    perspective_quad(s, 2.0f, 0x0000FFFF);
    show_copy(s);
    display_copy(s);
    run(s);
    EXPECT_EQ(display_pixel(40, 264) >> 8, 0xFF0000u);

    Stream next;
    setup(next);
    quad(next, -0.1f, 0.1f, 0x00FF00FF);
    copy_square(next);  // as big as the red one
    run(next);
    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(320, 264) >> 8, 0x0000FFu);  // the quad, halfway
    EXPECT_EQ(display_pixel(40, 264) >> 8, 0xFF0000u);

    Stream rest;
    show_copy(rest);
    display_copy(rest);
    run(rest);
    EXPECT_EQ(display_pixel(40, 264) >> 8, 0x00FF00u);
}

// A replay starts from the EFB the newest frame started with. Where the display copy
// before it cleared less than color, alpha and depth, that is the guest's EFB as the
// frame began, kept from the frame after the first that needed it.
TEST_F(GxGpu, FramesNotClearedByTheirDisplayCopyReplayFromTheKeptEfb) {
    struct Case {
        const char* name;
        bool clear_depth, clear;
        uint32_t left_behind;  // what the frame before left at GX column 256
    };
    for (const Case& c : {Case{"no clear", true, false, 0xFF0000FF}, Case{"no depth clear", false, true, 0x000000FF}}) {
        rebuild(1);
        renderer->set_interpolation(true);
        for (const float x : {0.0f, -2.0f}) {  // quads at GX columns 288-351, then 224-287
            Stream s;
            setup(s);
            perspective_quad(s, x, 0xFF0000FF);
            display_copy(s, c.clear_depth, c.clear);
            run(s);
        }
        EXPECT_EQ(renderer->recorded_frames(), 1u) << c.name;
        // Each display copy prepares the next frame, starting with the second copy.
        EXPECT_EQ(renderer->stats().preserved_starts, 1u) << c.name;
        EXPECT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::None) << c.name;

        Stream s;
        setup(s);
        perspective_quad(s, 2.0f, 0xFF0000FF);  // 352-415
        display_copy(s, c.clear_depth, c.clear);
        run(s);
        EXPECT_EQ(renderer->stats().preserved_starts, 2u) << c.name;
        ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered) << c.name;
        EXPECT_EQ(display_pixel(320, 264), 0xFF0000FFu) << c.name;  // the quad, halfway
        EXPECT_EQ(display_pixel(400, 264), 0x000000FFu) << c.name;  // not the newest frame's
        EXPECT_EQ(display_pixel(256, 264), c.left_behind) << c.name;
    }
}

// A replay starts from the clear of the display copy before the newest frame, not from
// the one that ends it.
TEST_F(GxGpu, ReplaysStartFromTheClearThatStartedTheFrame) {
    auto depth_tested_quad = [](Stream& s, float x) {
        setup(s);
        s.bp(bp::kZMode, 1u | 3u << 1 | 1u << 4);  // less or equal, with updates
        perspective_quad(s, x, 0xFF0000FF);
    };
    // Frame 2 starts from blue at far depth and ends clearing to green at near depth.
    renderer->set_interpolation(true);
    Stream s;
    display_copy(s);  // starts the recording
    depth_tested_quad(s, -2.0f);
    display_copy(s, true, true, 0x0000FFFF, 0xFFFFFF);
    depth_tested_quad(s, 2.0f);
    display_copy(s, true, true, 0x00FF00FF, 0);
    run(s);
    const uint32_t background = display_pixel(40, 264), quad = display_pixel(384, 264);
    EXPECT_EQ(background >> 8, 0x0000FFu);
    EXPECT_EQ(quad >> 8, 0xFF0000u);
    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(40, 264), background);
    EXPECT_EQ(display_pixel(320, 264), quad);  // halfway
    ASSERT_EQ(renderer->render_interpolated(1.0f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(40, 264), background);
    EXPECT_EQ(display_pixel(384, 264), quad);

    // Frame 2 starts from whatever frame 1 left: it is not replayed.
    rebuild(1);
    renderer->set_interpolation(true);
    Stream unknown;
    display_copy(unknown);
    depth_tested_quad(unknown, -2.0f);
    display_copy(unknown, true, false);
    depth_tested_quad(unknown, 2.0f);
    display_copy(unknown);
    run(unknown);
    EXPECT_EQ(renderer->recorded_frames(), 2u);
    EXPECT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::None);
}

// Copies a replay redoes may read EFB lines the clear that started the frame left alone:
// (a) a sampled texture copy from below the cleared top half, and (b) a display copy
// whose deflicker filter reads the line above it. The first such frame is not replayed;
// from the next on, the guest's EFB beyond the clear is kept for the replays.
TEST_F(GxGpu, ReplaysKeepTheEfbTheirCopiesReadBeyondTheClear) {
    // A display copy of GX lines `y` to `y + h - 1` that clears them to black at far depth.
    auto display_lines = [](Stream& s, uint32_t y, uint32_t h) {
        s.bp(bp::kClearAR, 0);
        s.bp(bp::kClearGB, 0);
        s.bp(bp::kClearZ, 0xFFFFFF);
        s.bp(bp::kBlendMode, 0x18);
        s.bp(bp::kZMode, 1u << 4);
        s.bp(bp::kCopySource, y << 10);
        s.bp(bp::kCopySize, (kEfbWidth - 1) | (h - 1) << 10);
        s.bp(bp::kCopyYScale, 256);
        s.bp(bp::kCopyExecute, 1u << 14 | 1u << 11);  // no clamping to the source lines
        s.bp(bp::kZMode, 0);
    };

    renderer->set_interpolation(true);
    for (const float x : {0.0f, -2.0f, 2.0f}) {
        Stream s;
        setup(s);
        perspective_quad(s, x, 0xFF0000FF);
        s.bp(bp::kCopySource, 300u << 10);
        s.bp(bp::kCopySize, 31u | 31u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, 6u << 4);  // RGBA8 texture copy of GX lines 300-331, no clear
        setup(s);
        texture_stage(s, 0x00100000, 32, 32);
        s.bp(0xC0, 0x8FFF8);  // color: d = texture color
        s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
        quad(s, -1.0f, -0.5f, 0xFFFFFFFF);
        display_lines(s, 0, 264);
        run(s);
        if (x == -2.0f) EXPECT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::None);
    }
    ASSERT_EQ(renderer->recorded_frames(), 2u);
    EXPECT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);

    // GX line 0, white only in the first frame, is blurred into the top display line.
    rebuild(1);
    renderer->set_interpolation(true);
    uint32_t top = 0;
    for (const float x : {0.0f, -2.0f, 2.0f}) {
        Stream s;
        setup(s);
        if (x == 0.0f) band(s, line_y(0), line_y(1), 0xFFFFFFFF);
        perspective_quad(s, x, 0xFF0000FF);
        s.bp(bp::kCopyFilter0, 8u | 56u << 18);  // taps 0 (the line above) and 3 (the line)
        s.bp(bp::kCopyFilter1, 0);
        display_lines(s, 1, 263);
        run(s);
        if (x == -2.0f) EXPECT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::None);
        top = display_pixel(10, 0);
    }
    EXPECT_EQ(top >> 24, 32u);  // 255 * 8 / 64
    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(10, 0), top);
    EXPECT_EQ(display_pixel(320, 240), 0xFF0000FFu);  // the quad, halfway (display line 240 is GX line 241)
}

// Retro Rewind draws into EFB scratch space below the 608x456 rectangle its display copy
// shows and clears, and copies from there. Here the first frame leaves green at near
// depth in GX lines 470-501; every frame draws blue behind it there (depth tested, so
// it stays hidden), copies a square of it and shows that in a strip along the left
// edge. Replays must start from that green and its depth, at any scale and with MSAA.
TEST_F(GxGpu, ReplaysKeepScratchSpaceBeyondTheDisplayedRectangle) {
    struct Case {
        uint32_t scale, msaa;
    };
    for (const Case c : {Case{1, 1}, Case{2, 4}}) {
        rebuild(c.scale, {.msaa = c.msaa});
        renderer->set_interpolation(true);
        const uint32_t k = c.scale;
        for (const float x : {0.0f, -2.0f, 2.0f}) {
            Stream s;
            setup(s);
            if (x == 0.0f) {
                s.bp(bp::kZMode, 1u | 7u << 1 | 1u << 4);  // always pass, update: near depth
                band(s, line_y(470), line_y(502), 0x00FF00FF);
            }
            s.bp(bp::kZMode, 1u | 1u << 1);  // less, no update: behind the green
            band(s, line_y(470), line_y(502), 0x0000FFFF, -0.5f);
            s.bp(bp::kZMode, 0);
            perspective_quad(s, x, 0xFF0000FF);
            s.bp(bp::kCopySource, 480u | 470u << 10);
            s.bp(bp::kCopySize, 31u | 31u << 10);
            s.bp(bp::kCopyDest, 0x00100000 >> 5);
            s.bp(bp::kCopyExecute, 6u << 4);  // RGBA8 texture copy, no clear
            setup(s);
            texture_stage(s, 0x00100000, 32, 32);
            s.bp(0xC0, 0x8FFF8);  // color: d = texture color
            s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
            quad(s, -1.0f, -0.5f, 0xFFFFFFFF);
            // The display copy of the 608x456 rectangle, clearing it to black at far depth.
            s.bp(bp::kClearAR, 0);
            s.bp(bp::kClearGB, 0);
            s.bp(bp::kClearZ, 0xFFFFFF);
            s.bp(bp::kBlendMode, 0x18);
            s.bp(bp::kZMode, 1u << 4);
            s.bp(bp::kCopySource, 0);
            s.bp(bp::kCopySize, 607u | 455u << 10);
            s.bp(bp::kCopyYScale, 256);
            s.bp(bp::kCopyExecute, 1u << 14 | 1u << 11);
            s.bp(bp::kZMode, 0);
            run(s);
            if (x == -2.0f) {
                EXPECT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::None) << "scale " << k;
            }
        }
        ASSERT_EQ(renderer->display_width(), 608 * k);
        EXPECT_EQ(display_pixel(40 * k, 264 * k), 0x00FF00FFu) << "scale " << k;
        EXPECT_EQ(renderer->stats().preserved_starts, 2u) << "scale " << k;
        for (const float alpha : {0.5f, 1.0f}) {
            ASSERT_EQ(renderer->render_interpolated(alpha), VkRenderer::Interpolated::Rendered) << "scale " << k;
            EXPECT_EQ(display_pixel(40 * k, 264 * k), 0x00FF00FFu) << "scale " << k << " alpha " << alpha;
            EXPECT_EQ(display_pixel(320 * k, 264 * k), alpha < 1.0f ? 0xFF0000FFu : 0x000000FFu) << "scale " << k;
            EXPECT_EQ(display_pixel(384 * k, 264 * k), alpha < 1.0f ? 0x000000FFu : 0xFF0000FFu) << "scale " << k;
        }
        // The guest's EFB is left alone: the scratch space keeps its green.
        EXPECT_EQ(pixel(500 * k, 480 * k), 0x00FF00FFu) << "scale " << k;
    }
}

// Reads `rows` rows of tiles, `stride` bytes apart, of a `width` x `height` texture at
// `address` in guest memory and decodes them.
std::vector<uint8_t> read_texture(const Memory& mem, uint32_t address, uint32_t format, uint32_t width,
                                  uint32_t height, uint32_t stride, uint32_t rows) {
    const uint32_t row_bytes = texture_byte_size(format, width, texture_tile(format).height);
    std::vector<uint8_t> tiles(texture_byte_size(format, width, height));
    for (uint32_t row = 0; row < rows; ++row) {
        EXPECT_TRUE(mem.copy_out(address + row * stride, {tiles.data() + row * row_bytes, row_bytes}));
    }
    std::vector<uint8_t> texels(size_t{width} * height * 4);
    decode_texture(format, width, height, tiles.data(), nullptr, 0, texels.data());
    return texels;
}

// Draws the RGBA8 texture copy at `address` (`width` x `height`) over the whole EFB.
void show_texture(Stream& s, uint32_t address, uint32_t width, uint32_t height) {
    setup(s);
    texture_stage(s, address, width, height);
    s.bp(0xC0, 0x8FFF8);  // color: d = texture color
    s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
    quad(s, -1.0f, 1.0f, 0xFFFFFFFF);
}

TEST_F(GxGpu, IdleTextureCopiesKeepTheirPixelsUntilTheGuestOverwritesThem) {
    constexpr uint32_t kDest = 0x00100000;
    Stream make;
    setup(make);
    quad(make, -1.0f, 1.0f, 0xFF0000FF);
    copy_and_clear(make);
    Stream sample;
    show_texture(sample, kDest, 64, 64);
    for (bool readback : {false, true}) {
        SCOPED_TRACE(readback);
        if (readback) rebuild(1, {.copy_readback = true});
        run(make);
        age_textures();
        run(sample);
        EXPECT_EQ(pixel(100, 100), 0xFF0000FFu);
        EXPECT_EQ(renderer->stats().efb_copy_samples, readback ? 0u : 1u);
        EXPECT_EQ(renderer->stats().texture_decodes, readback ? 1u : 0u);

        solid_rgba8_tile(mem, kDest, 0, 0, 255, 255);
        renderer->invalidate_textures();
        run(sample);
        EXPECT_EQ(pixel(100, 100), 0x0000FFFFu);
    }
}

TEST_F(GxGpu, IdleCopiesWithBrokenMarkersAndOrdinaryTexturesExpire) {
    constexpr uint32_t kDest = 0x00100000;
    Stream make;
    setup(make);
    copy_and_clear(make);
    run(make);

    // Restoring the marker after a sweep must not bring back the old GPU image.
    const uint32_t second = mem.read32(kDest + 4);
    mem.write32(kDest + 4, second ^ 1u);
    age_textures();
    mem.write32(kDest + 4, second);
    Stream sample;
    show_texture(sample, kDest, 64, 64);
    run(sample);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 0u);
    EXPECT_EQ(renderer->stats().texture_decodes, 1u);

    age_textures();
    run(sample);
    EXPECT_EQ(renderer->stats().texture_decodes, 2u);
}

// With copy_readback, texture copies write their texels to guest memory as the console
// does: tiled in their texture format, a row of tiles every `stride` bytes, at 1x from a
// scaled or multisampled EFB. Without it only the marker is written.
TEST_F(GxGpu, TextureCopiesWriteTheirTexelsToGuestMemoryWhenAsked) {
    constexpr uint32_t kDest = 0x00100000, kSpan = 4096;
    constexpr uint32_t kRowBytes = 16 * 64, kStride = 40 * 32;  // 64 RGBA8 texels take 1024 bytes a row
    auto draw_and_copy = [](Stream& s) {
        setup(s);
        quad(s, -1.0f, 0.0f, 0xFF0000FF);  // GX columns 0-319 red
        quad(s, 0.0f, 1.0f, 0x00FF0080);   // the rest green, alpha 0x80
        s.bp(bp::kCopySource, 288u | 100u << 10);
        s.bp(bp::kCopySize, 63u | 7u << 10);  // 64x8: two rows of tiles
        s.bp(bp::kCopyDest, kDest >> 5);
        s.bp(bp::kCopyStride, kStride / 32);
        s.bp(bp::kCopyExecute, texture_copy(6));
    };
    auto untouched = [this](uint32_t from, uint32_t to) {
        for (uint32_t i = from; i < to; ++i) {
            if (mem.read8(kDest + i) != 0xCD) return false;
        }
        return true;
    };
    const std::vector<uint8_t> filler(kSpan, 0xCD);

    ASSERT_TRUE(mem.copy_in(kDest, filler));
    Stream plain;
    draw_and_copy(plain);
    run(plain);
    EXPECT_TRUE(untouched(8, kSpan));  // the marker only
    EXPECT_EQ(renderer->stats().copy_readbacks, 0u);

    struct Case {
        uint32_t scale, msaa;
    };
    for (const Case c : {Case{1, 1}, Case{2, 4}}) {
        rebuild(c.scale, {.msaa = c.msaa, .copy_readback = true});
        ASSERT_TRUE(mem.copy_in(kDest, filler));
        Stream s;
        draw_and_copy(s);
        run(s);
        EXPECT_EQ(renderer->stats().copy_readbacks, 1u);
        const auto texels = read_texture(mem, kDest, texfmt::kRGBA8, 64, 8, kStride, 2);
        for (uint32_t y = 0; y < 8; ++y) {
            for (const uint32_t x : {0u, 31u, 32u, 63u}) {
                EXPECT_EQ(efb_pixel(texels, x, y, 64), x < 32 ? 0xFF0000FFu : 0x00FF0080u)
                    << "scale " << c.scale << " at " << x << "," << y;
            }
        }
        EXPECT_TRUE(untouched(kRowBytes, kStride)) << "scale " << c.scale;  // between the rows
        EXPECT_TRUE(untouched(kStride + kRowBytes, kSpan)) << "scale " << c.scale;

        // Texture loads still find the copy on the GPU.
        Stream sample;
        show_texture(sample, kDest, 64, 8);
        run(sample);
        EXPECT_EQ(renderer->stats().efb_copy_samples, 1u) << "scale " << c.scale;
        EXPECT_EQ(renderer->stats().texture_decodes, 0u) << "scale " << c.scale;
    }
}

// Every copy format lands in guest memory in its texture layout, holding the texel the
// GPU copy is sampled as: the first texels of a copy of a solid color and depth.
TEST_F(GxGpu, TextureCopyReadbacksEncodeEveryCopyFormat) {
    rebuild(1, {.copy_readback = true});
    struct Case {
        const char* name;
        uint32_t format;
        bool intensity, depth;
        std::vector<uint8_t> bytes;
    };
    // The color is (0x40, 0x80, 0xC0, 0xA0), its intensity 116; the depth 0x123456.
    const Case cases[] = {
        {"I4", 0, true, false, {0x77}},           {"I8", 1, true, false, {0x74}},
        {"IA4", 2, true, false, {0xA7}},          {"IA8", 3, true, false, {0xA0, 0x74}},
        {"R4", 0, false, false, {0x44}},          {"RA8", 3, false, false, {0xA0, 0x40}},
        {"RGB565", 4, false, false, {0x44, 0x18}}, {"RGB5A3", 5, false, false, {0x54, 0x8C}},
        {"RGBA8", 6, false, false, {0xA0, 0x40}}, {"A8", 7, false, false, {0xA0}},
        {"R8", 8, false, false, {0x40}},          {"G8", 9, false, false, {0x80}},
        {"B8", 10, false, false, {0xC0}},         {"RG8", 11, false, false, {0x80, 0x40}},
        {"GB8", 12, false, false, {0xC0, 0x80}},  {"Z4", 0, false, true, {0x11}},
        {"Z8", 1, false, true, {0x12}},           {"Z16", 3, false, true, {0x12, 0x34}},
        {"Z24X8", 6, false, true, {0xFF, 0x12}},  {"Z8M", 9, false, true, {0x34}},
        {"Z8L", 10, false, true, {0x56}},         {"Z16L", 12, false, true, {0x34, 0x56}},
    };
    Stream s;
    setup(s);
    s.bp(bp::kClearZ, 0x123456);
    s.bp(bp::kZMode, 1u << 4);
    copy_and_clear(s);
    s.bp(bp::kZMode, 0);
    quad(s, -1.0f, 1.0f, 0x4080C0A0);
    run(s);
    const auto setup_readbacks = renderer->stats().copy_readbacks;
    uint32_t dest = 0x00100000;
    for (const Case& c : cases) {
        dest += 0x1000;
        ASSERT_TRUE(mem.copy_in(dest, std::vector<uint8_t>(64, 0xCD)));
        Stream copy;
        copy.bp(bp::kPeControl, c.depth ? 3 : 1);
        copy.bp(bp::kCopySource, 0);
        copy.bp(bp::kCopySize, 7u | 7u << 10);
        copy.bp(bp::kCopyDest, dest >> 5);
        copy.bp(bp::kCopyStride, 0);
        copy.bp(bp::kCopyExecute, texture_copy(c.format, c.intensity));
        copy.bp(bp::kPeControl, 1);
        run(copy);
        for (size_t i = 0; i < c.bytes.size(); ++i) EXPECT_EQ(mem.read8(dest + i), c.bytes[i]) << c.name << " byte " << i;
    }
    EXPECT_EQ(renderer->stats().copy_readbacks - setup_readbacks, std::size(cases));
}

// Half-size copies of a scaled EFB average the four GX pixels of each texel.
TEST_F(GxGpu, TextureCopyReadbacksAreAtNativeResolution) {
    rebuild(3, {.copy_readback = true});
    Stream s;
    setup(s);
    quad(s, -1.0f, 0.0f, 0xFF0000FF);
    quad(s, 0.0f, 1.0f, 0x00FF00FF);
    s.bp(bp::kCopySource, 313u);
    s.bp(bp::kCopySize, 15u | 3u << 10);  // GX columns 313-328: texel 3 averages 319 and 320
    s.bp(bp::kCopyDest, 0x00100000 >> 5);
    s.bp(bp::kCopyExecute, texture_copy(6) | 1u << 9);
    run(s);
    const auto texels = read_texture(mem, 0x00100000, texfmt::kRGBA8, 8, 2, 0, 1);
    EXPECT_EQ(efb_pixel(texels, 2, 0, 8), 0xFF0000FFu);
    EXPECT_EQ(efb_pixel(texels, 3, 1, 8), 0x808000FFu);
    EXPECT_EQ(efb_pixel(texels, 4, 0, 8), 0x00FF00FFu);
}

// A written-back copy stays on the GPU while its texels are in guest memory; once the
// guest has written there (and invalidated its textures, as it must), loads decode memory.
TEST_F(GxGpu, WrittenBackCopiesGiveWayToGuestWrites) {
    rebuild(2, {.copy_readback = true});
    Stream s;
    setup(s);
    quad(s, -1.0f, 1.0f, 0xFF0000FF);
    s.bp(bp::kCopySource, 0);
    s.bp(bp::kCopySize, 3u | 3u << 10);
    s.bp(bp::kCopyDest, 0x00100000 >> 5);
    s.bp(bp::kCopyExecute, texture_copy(6));
    show_texture(s, 0x00100000, 4, 4);
    run(s);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 1u);
    EXPECT_EQ(pixel(100, 100), 0xFF0000FFu);

    solid_rgba8_tile(mem, 0x00100000, 0x00, 0x00, 0xFF, 0xFF);
    Stream again;
    again.bp(bp::kTexInvalidate, 0);
    show_texture(again, 0x00100000, 4, 4);
    run(again);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 1u);
    EXPECT_EQ(renderer->stats().texture_decodes, 1u);
    EXPECT_EQ(pixel(100, 100), 0x0000FFFFu);
}

// Rows of tiles past the end of RAM are dropped; the rest are written and the copy stays usable.
TEST_F(GxGpu, TextureCopyReadbacksStopAtTheEndOfRam) {
    rebuild(1, {.copy_readback = true});
    constexpr uint32_t kDest = Memory::kMem1Size - 1024;  // physical: one row of 64 RGBA8 texels left
    ASSERT_TRUE(Memory::is_mapped(kDest, 1024));
    ASSERT_FALSE(Memory::is_mapped(kDest + 1024, 1));
    Stream s;
    setup(s);
    quad(s, -1.0f, 1.0f, 0xFF0000FF);
    s.bp(bp::kCopySource, 0);
    s.bp(bp::kCopySize, 63u | 7u << 10);  // two rows of tiles
    s.bp(bp::kCopyDest, kDest >> 5);
    s.bp(bp::kCopyStride, 0);
    s.bp(bp::kCopyExecute, texture_copy(6));
    run(s);
    EXPECT_EQ(renderer->stats().copy_readbacks, 1u);
    const auto texels = read_texture(mem, kDest, texfmt::kRGBA8, 64, 4, 0, 1);
    EXPECT_EQ(efb_pixel(texels, 63, 3, 64), 0xFF0000FFu);

    Stream sample;
    show_texture(sample, kDest, 64, 8);
    run(sample);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 1u);
}

// Replays redo a frame's copies on the GPU only: guest memory keeps what the game copied.
TEST_F(GxGpu, ReplaysNeverWriteCopiesToGuestMemory) {
    rebuild(1, {.copy_readback = true});
    renderer->set_interpolation(true);
    for (const float x : {0.0f, -2.0f, 2.0f}) {
        Stream s;
        setup(s);
        perspective_quad(s, x, 0xFF0000FF);
        s.bp(bp::kCopySource, 304u | 248u << 10);
        s.bp(bp::kCopySize, 31u | 31u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, texture_copy(6));
        setup(s);
        texture_stage(s, 0x00100000, 32, 32);
        s.bp(0xC0, 0x8FFF8);  // color: d = texture color
        s.bp(0xC1, 0x8FFC0);  // alpha: d = texture alpha
        quad(s, -1.0f, -0.5f, 0xFFFFFFFF);
        display_copy(s, true, true, 0x000000FF);
        run(s);
    }
    EXPECT_EQ(renderer->stats().copy_readbacks, 3u);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 3u);
    std::vector<uint8_t> written(texture_byte_size(texfmt::kRGBA8, 32, 32));
    ASSERT_TRUE(mem.copy_out(0x00100000, written));
    EXPECT_EQ(efb_pixel(read_texture(mem, 0x00100000, texfmt::kRGBA8, 32, 32, 0, 8), 16, 16, 32), 0x000000FFu);

    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(40, 264) >> 8, 0xFF0000u);  // the copy, refreshed halfway
    std::vector<uint8_t> after(written.size());
    ASSERT_TRUE(mem.copy_out(0x00100000, after));
    EXPECT_EQ(after, written);
    EXPECT_EQ(renderer->stats().copy_readbacks, 3u);
}

// A triangle strip of `count` vertices zigzagging over the whole EFB: at about 150
// bytes per vertex, from 40,000 vertices or so too big for a recording chunk.
void zigzag(Stream& s, uint16_t count, uint32_t rgba) {
    s.cp(cp::kVcdLo, 1u << 9 | 1u << 13);
    s.cp(cp::kVatA, 1u | 4u << 1 | 1u << 13 | 5u << 14);
    s.u8(0x98);  // triangle strip, VAT 0
    s.u16(count);
    const float corners[4][2] = {{-1, 1}, {1, 1}, {-1, -1}, {1, -1}};
    for (uint32_t i = 0; i < count; ++i) {
        for (float v : {corners[i % 4][0], corners[i % 4][1], 0.0f}) s.u32(std::bit_cast<uint32_t>(v));
        s.u32(rgba);
    }
}

TEST_F(GxGpu, DrawsTooBigToRecordAreDrawnButNeverRecorded) {
    renderer->set_interpolation(true);
    // Frame 2 fills two recording chunks; frame 5 reuses its slot with a draw bigger than
    // a chunk, which must not be written into the second one.
    for (int frame = 1; frame <= 5; ++frame) {
        Stream s;
        setup(s);
        if (frame == 2) {
            zigzag(s, 22000, 0x0000FFFF);
            zigzag(s, 22000, 0x0000FFFF);
        } else if (frame == 5) {
            zigzag(s, 65535, 0x00FF00FF);
        } else {
            quad(s, -1.0f, 1.0f, 0x0000FFFF);
        }
        run(s);
        if (frame == 5) EXPECT_EQ(pixel(320, 264), 0x00FF00FFu);
        Stream copy;
        display_copy(copy);
        run(copy);
    }
    EXPECT_EQ(renderer->stats().skipped_draws, 0u);
    EXPECT_EQ(renderer->recorded_frames(), 3u);  // frames 2 to 4
    EXPECT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::None);
}

// Replays draw into an EFB of their own: one in the middle of the next frame shows the
// interpolated pose and leaves what that frame has drawn so far alone.
TEST_F(GxGpu, ReplaysLeaveTheFrameBeingDrawnAlone) {
    renderer->set_interpolation(true);
    for (const float x : {0.0f, -2.0f, 2.0f}) {
        Stream s;
        setup(s);
        perspective_quad(s, x, 0xFF0000FF);
        display_copy(s);
        run(s);
    }
    Stream s;
    setup(s);
    quad(s, -1.0f, -0.5f, 0x00FF00FF);  // the next frame: GX columns 0-159
    run(s);
    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(320, 264), 0xFF0000FFu);  // the quad, halfway
    EXPECT_EQ(display_pixel(40, 264), 0x000000FFu);   // not the next frame
    EXPECT_EQ(pixel(40, 264), 0x00FF00FFu);           // which is still in the EFB
    EXPECT_EQ(pixel(320, 264), 0x00000000u);  // cleared by the last display copy

    Stream rest;
    setup(rest);
    perspective_quad(rest, 4.0f, 0xFF0000FF);
    display_copy(rest);
    run(rest);
    EXPECT_EQ(display_pixel(40, 264), 0x00FF00FFu);
    EXPECT_EQ(display_pixel(448, 264), 0xFF0000FFu);  // the next frame's quad, centered at 448
    EXPECT_EQ(display_pixel(320, 264), 0x000000FFu);
}

TEST_F(GxGpu, AnisotropicFilteringIsClampedToTheDevice) {
    EXPECT_EQ(renderer->anisotropy(), 1u);  // off unless asked for
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(host.physical_device(), &properties);
    const uint32_t limit =
        host.sampler_anisotropy() ? static_cast<uint32_t>(properties.limits.maxSamplerAnisotropy) : 1u;
    for (const uint32_t requested : {0u, 4u, 64u}) {
        rebuild(1, {.anisotropy = requested});
        EXPECT_EQ(renderer->anisotropy(), std::clamp(requested, 1u, limit));
    }

    // A trilinear 8x8 texture with its 4x4 mip (both solid) samples the same with it.
    for (uint32_t tile = 0; tile < 5; ++tile) solid_rgba8_tile(mem, 0x00100000 + 64 * tile, 0x20, 0x40, 0x80, 0xFF);
    Stream s;
    setup(s);
    texture_stage(s, 0x00100000, 8, 8);
    s.bp(bp::kTexMode0, 6u << 5 | 1u << 4);  // linear, mipmaps blended
    s.bp(bp::kTexMode1, 16u << 8);           // LOD 0 to 1
    s.bp(0xC0, 0x8FFF8);
    s.bp(0xC1, 0x8FFC0);
    quad(s, -1.0f, 1.0f, 0xFFFFFFFF);
    run(s);
    EXPECT_EQ(pixel(100, 100), 0x204080FFu);
    EXPECT_EQ(pixel(500, 400), 0x204080FFu);
}

// The copy filter MKW programs for interlaced TVs (7 taps, 7 7 12 12 12 7 7) blurs a
// horizontal edge at 1x, and above 1x too unless the renderer drops that blur.
TEST_F(GxGpu, ScaledDisplayCopiesDropTheDeflickerBlurUnlessKept) {
    struct Case {
        uint32_t scale;
        bool copy_filter;
        uint32_t last_white, first_black;  // the display lines at the edge
    };
    // Line 263 (GX) mixes 50/64 white with 14/64 black: 199.
    for (const Case c : {Case{1, false, 199, 56}, Case{2, true, 199, 56}, Case{2, false, 255, 0}}) {
        rebuild(c.scale, {.copy_filter = c.copy_filter});
        Stream s;
        setup(s);
        band(s, 1.0f, 0.0f, 0xFFFFFFFF);  // GX lines 0-263 white, the rest black
        s.bp(bp::kCopyFilter0, 7u | 7u << 6 | 12u << 12 | 12u << 18);
        s.bp(bp::kCopyFilter1, 12u | 7u << 6 | 7u << 12);
        display_copy(s);
        run(s);
        const uint32_t k = c.scale;
        EXPECT_EQ(display_pixel(100, 100 * k) >> 24, 255u) << "scale " << k << " filter " << c.copy_filter;
        EXPECT_EQ(display_pixel(100, 264 * k - 1) >> 24, c.last_white) << "scale " << k;
        EXPECT_EQ(display_pixel(100, 264 * k) >> 24, c.first_black) << "scale " << k;
    }

    // A filter that darkens (taps summing to 40 of 64) keeps doing so without its blur.
    rebuild(2, {.copy_filter = false});
    Stream s;
    setup(s);
    band(s, 1.0f, -1.0f, 0xFFFFFFFF);
    s.bp(bp::kCopyFilter0, 4u | 4u << 6 | 8u << 12 | 8u << 18);
    s.bp(bp::kCopyFilter1, 8u | 4u << 6 | 4u << 12);
    display_copy(s);
    run(s);
    EXPECT_EQ(display_pixel(100, 300) >> 24, 159u);  // 255 * 40 / 64
}

// With 4x MSAA a diagonal edge is smoothed, while draws, pixel format changes, color and
// depth EFB copies sampled back, display copies and interpolated replays all still work
// (and cleanly under the validation layer).
TEST_F(GxGpu, MultisampledEfbsResolveIntoCopiesAndReplays) {
    rebuild(2, {.msaa = 4});
    if (renderer->msaa() == 1) GTEST_SKIP() << "the device has no 4x or 2x MSAA for the EFB";
    constexpr uint32_t k = 2;

    // A triangle over the top-left half: pixels along its diagonal are partly covered.
    Stream s;
    setup(s);
    s.cp(cp::kVcdLo, 1u << 9 | 1u << 13);
    s.cp(cp::kVatA, 1u | 4u << 1 | 1u << 13 | 5u << 14);
    s.u8(0x90);  // triangles
    s.u16(3);
    for (const auto& c : {std::array<float, 2>{-1, 1}, std::array<float, 2>{1, 1}, std::array<float, 2>{-1, -1}}) {
        for (float v : {c[0], c[1], 0.0f}) s.u32(std::bit_cast<uint32_t>(v));
        s.u32(0xFF0000FF);
    }
    run(s);
    std::vector<uint8_t> efb;
    std::string error;
    ASSERT_TRUE(renderer->read_efb(efb, &error)) << error;
    uint32_t partial = 0;
    for (uint32_t x = 0; x < renderer->efb_width(); ++x) {
        const uint32_t red = efb_pixel(efb, x, 264 * k, renderer->efb_width()) >> 24;
        if (red != 0 && red != 255) ++partial;
    }
    EXPECT_GT(partial, 0u);
    EXPECT_EQ(efb_pixel(efb, 10, 10, renderer->efb_width()), 0xFF0000FFu);

    // Pixel format changes reinterpret every sample.
    Stream formats;
    setup(formats);
    formats.bp(bp::kPeControl, 0);           // RGB8_Z24
    quad(formats, -1.0f, 1.0f, 0x000100FF);  // bits 0x000100
    formats.bp(bp::kPeControl, 1);           // RGBA6_Z24 reads them as r 0, g 0, b 4, a 0
    formats.bp(bp::kCopyExecute, 6u << 4);
    run(formats);
    EXPECT_EQ(pixel(10, 10), 0x00001000u);
    EXPECT_EQ(renderer->stats().format_changes, 2u);  // there and back

    // A copy clearing only the alpha keeps the color of every sample.
    Stream masked;
    setup(masked);
    masked.bp(bp::kClearAR, 0x20u << 8);
    quad(masked, -1.0f, 1.0f, 0xFF8000FF);
    masked.bp(bp::kBlendMode, 0x10);  // alpha updates only
    copy_and_clear(masked);           // GX pixels 0-63
    run(masked);
    EXPECT_EQ(pixel(10, 10), 0xFF800020u);
    EXPECT_EQ(pixel(64 * k - 1, 64 * k - 1), 0xFF800020u);
    EXPECT_EQ(pixel(64 * k, 10), 0xFF8000FFu);

    // An EFB copy sampled back, and a display copy.
    Stream copy;
    setup(copy);
    quad(copy, -1.0f, 1.0f, 0xFF8000FF);
    copy_and_clear(copy);
    setup(copy);
    texture_stage(copy, 0x00100000, 64, 64);
    copy.bp(0xC0, 0x8FFF8);
    copy.bp(0xC1, 0x8FFC0);
    quad(copy, -1.0f, 1.0f, 0xFFFFFFFF);
    display_copy(copy);
    run(copy);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 1u);
    EXPECT_EQ(display_pixel(10 * k, 10 * k), 0xFF8000FFu);

    // A depth copy reads the multisampled depth buffer.
    Stream depth;
    setup(depth);
    depth.bp(bp::kClearZ, 0x123456);
    depth.bp(bp::kZMode, 1u << 4);
    copy_and_clear(depth);
    depth.bp(bp::kPeControl, 3);  // Z24: copies read the depth buffer
    depth.bp(bp::kCopySource, 0);
    depth.bp(bp::kCopySize, 63 | 63u << 10);
    depth.bp(bp::kCopyDest, 0x00200000 >> 5);
    depth.bp(bp::kCopyExecute, 6u << 4);  // Z24X8
    depth.bp(bp::kPeControl, 1);
    depth.bp(bp::kZMode, 0);
    texture_stage(depth, 0x00200000, 64, 64);
    depth.bp(0xC0, 0x8FFF8);
    depth.bp(0xC1, 0x8FFC0);
    quad(depth, -1.0f, 1.0f, 0xFFFFFFFF);
    run(depth);
    EXPECT_EQ(renderer->stats().efb_copy_samples, 2u);
    EXPECT_EQ(pixel(10, 10), 0x123456FFu);
    EXPECT_EQ(pixel(64 * k - 1, 64 * k - 1), 0x123456FFu);

    // Interpolated replays, as at 1x.
    renderer->set_interpolation(true);
    for (const float x : {0.0f, -2.0f, 2.0f}) {
        Stream frame;
        setup(frame);
        perspective_quad(frame, x, 0xFF0000FF);
        display_copy(frame);
        run(frame);
    }
    ASSERT_EQ(renderer->render_interpolated(0.5f), VkRenderer::Interpolated::Rendered);
    EXPECT_EQ(display_pixel(320 * k, 264 * k), 0xFF0000FFu);
    EXPECT_EQ(display_pixel(284 * k, 264 * k), 0x000000FFu);
    EXPECT_EQ(display_pixel(356 * k, 264 * k), 0x000000FFu);
}

// Draws, an EFB-to-texture copy with clear, a display copy and both readbacks under
// VK_LAYER_KHRONOS_validation: the layer must not report a single error. Skipped
// when the layer is not installed.
TEST(GxRender, RunsCleanUnderTheValidationLayer) {
    VkHost host;
    std::string error;
    if (!host.init({.headless = true, .validation = true}, &error)) GTEST_SKIP() << error;
    Memory mem;
    {
        VkRenderer renderer(host, mem);
        ASSERT_TRUE(renderer.init(&error)) << error;
        CommandProcessor processor(mem, &renderer);

        Stream s;
        setup(s);
        quad(s, -1.0f, 0.0f, 0xFF8000FF);
        s.bp(bp::kCopySource, 0);
        s.bp(bp::kCopySize, 63 | 63u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, 6u << 4 | 1u << 11);  // RGBA8 texture copy, then clear
        quad(s, 0.0f, 1.0f, 0x00FF00FF);
        s.bp(bp::kCopySize, (kEfbWidth - 1) | (kEfbHeight - 1) << 10);
        s.bp(bp::kCopyYScale, 256);
        s.bp(bp::kCopyExecute, 1u << 14);
        ASSERT_EQ(processor.run(s.bytes), s.bytes.size());
        EXPECT_EQ(renderer.stats().efb_copies, 1u);
        EXPECT_EQ(renderer.stats().display_copies, 1u);

        std::vector<uint8_t> pixels;
        ASSERT_TRUE(renderer.read_efb(pixels, &error)) << error;
        ASSERT_TRUE(renderer.read_display(pixels, &error)) << error;
        renderer.flush();
    }
    EXPECT_EQ(host.validation_errors(), 0u);
}
