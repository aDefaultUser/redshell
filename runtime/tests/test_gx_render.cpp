// End to end on the GPU: a GX command stream (an orthographic camera, one TEV stage
// passing the vertex color through and a quad) is executed by the Vulkan renderer
// headlessly and the EFB is read back. Skipped without a usable Vulkan driver.
#include <gtest/gtest.h>

#include <bit>
#include <cstdint>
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

void quad(Stream& s, float x0, float x1, uint32_t rgba) {
    s.cp(cp::kVcdLo, 1u << 9 | 1u << 13);                    // position and color 0, direct
    s.cp(cp::kVatA, 1u | 4u << 1 | 1u << 13 | 5u << 14);     // float xyz, RGBA8888
    s.u8(0x80);                                              // quads, VAT 0
    s.u16(4);
    const float corners[4][2] = {{x0, 1}, {x1, 1}, {x1, -1}, {x0, -1}};
    for (const auto& c : corners) {
        for (float v : {c[0], c[1], 0.0f}) s.u32(std::bit_cast<uint32_t>(v));
        s.u32(rgba);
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
