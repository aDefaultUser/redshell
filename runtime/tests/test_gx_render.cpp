// End to end on the GPU: a GX command stream (an orthographic camera, one TEV stage
// passing the vertex color through and a quad) is executed by the Vulkan renderer
// headlessly and the EFB is read back. Skipped without a usable Vulkan driver.
#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "gx/fifo.h"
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

// Fills a 4x4 RGBA8 texture tile with one texel: AR pairs, then GB pairs.
void solid_rgba8_tile(Memory& mem, uint32_t address, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (uint32_t i = 0; i < 16; ++i) {
        mem.write8(address + 2 * i, a);
        mem.write8(address + 2 * i + 1, r);
        mem.write8(address + 32 + 2 * i, g);
        mem.write8(address + 32 + 2 * i + 1, b);
    }
}

uint32_t efb_pixel(const std::vector<uint8_t>& rgba, uint32_t x, uint32_t y) {
    const size_t i = (size_t{y} * kEfbWidth + x) * 4;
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
    std::vector<uint8_t> frame;
    ASSERT_TRUE(renderer.read_display(frame, &error)) << error;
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
        renderer = std::make_unique<VkRenderer>(host, mem);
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
    uint32_t pixel(uint32_t x, uint32_t y) {
        std::vector<uint8_t> efb;
        std::string error;
        EXPECT_TRUE(renderer->read_efb(efb, &error)) << error;
        return efb.empty() ? 0 : efb_pixel(efb, x, y);
    }
    // An EFB-to-texture copy of the top-left 64x64 that clears what the masks allow.
    static void copy_and_clear(Stream& s) {
        s.bp(bp::kCopySource, 0);
        s.bp(bp::kCopySize, 63 | 63u << 10);
        s.bp(bp::kCopyDest, 0x00100000 >> 5);
        s.bp(bp::kCopyExecute, 6u << 4 | 1u << 11);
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
