// GX texture decoding: tile layouts and texel formats, checked against the
// formats' bit layouts on small hand-built textures.
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "gx/texture.h"

using namespace redshell::gx;

namespace {

using Rgba = std::array<uint8_t, 4>;

std::vector<uint8_t> decode(uint32_t format, uint32_t width, uint32_t height, const std::vector<uint8_t>& src,
                            const std::vector<uint8_t>& tlut = {}, uint32_t tlut_format = 0) {
    EXPECT_GE(src.size(), texture_byte_size(format, width, height));
    std::vector<uint8_t> out(width * height * 4, 0xCD);
    decode_texture(format, width, height, src.data(), tlut.empty() ? nullptr : tlut.data(), tlut_format, out.data());
    return out;
}

Rgba pixel(const std::vector<uint8_t>& image, uint32_t width, uint32_t x, uint32_t y) {
    const size_t i = (y * width + x) * 4;
    return {image[i], image[i + 1], image[i + 2], image[i + 3]};
}

}  // namespace

TEST(GxTexture, ByteSizesCoverWholeTiles) {
    EXPECT_EQ(texture_byte_size(texfmt::kI4, 8, 8), 32u);
    EXPECT_EQ(texture_byte_size(texfmt::kI4, 10, 10), 4u * 32);  // 2x2 tiles of 8x8
    EXPECT_EQ(texture_byte_size(texfmt::kI8, 8, 8), 2u * 32);    // 8x4 tiles
    EXPECT_EQ(texture_byte_size(texfmt::kRGB565, 4, 4), 32u);
    EXPECT_EQ(texture_byte_size(texfmt::kRGBA8, 4, 4), 64u);
    EXPECT_EQ(texture_byte_size(texfmt::kCMPR, 8, 8), 32u);
    EXPECT_EQ(texture_byte_size(texfmt::kC14X2, 640, 480), 640u * 480 * 2);
    EXPECT_EQ(palette_entries(texfmt::kC4), 16u);
    EXPECT_EQ(palette_entries(texfmt::kC8), 256u);
    EXPECT_FALSE(is_valid_texture_format(7));
    EXPECT_TRUE(is_palette_format(texfmt::kC14X2));
}

TEST(GxTexture, I8TilesAreRowMajorWithinAndAcrossTiles) {
    // 16x8 texture = 2x2 tiles of 8x4; byte k holds intensity k.
    std::vector<uint8_t> src(4 * 32);
    for (size_t k = 0; k < src.size(); ++k) src[k] = static_cast<uint8_t>(k);
    const auto image = decode(texfmt::kI8, 16, 8, src);
    EXPECT_EQ(pixel(image, 16, 0, 0), (Rgba{0, 0, 0, 0}));
    EXPECT_EQ(pixel(image, 16, 7, 3), (Rgba{31, 31, 31, 31}));
    EXPECT_EQ(pixel(image, 16, 8, 0), (Rgba{32, 32, 32, 32}));     // second tile of the first row
    EXPECT_EQ(pixel(image, 16, 9, 5), (Rgba{105, 105, 105, 105}));  // tile 3, texel 9
}

TEST(GxTexture, I4UsesTheHighNibbleFirst) {
    std::vector<uint8_t> src(32, 0);
    src[0] = 0xF0;
    src[1] = 0x08;
    const auto image = decode(texfmt::kI4, 8, 8, src);
    EXPECT_EQ(pixel(image, 8, 0, 0), (Rgba{255, 255, 255, 255}));
    EXPECT_EQ(pixel(image, 8, 1, 0), (Rgba{0, 0, 0, 0}));
    EXPECT_EQ(pixel(image, 8, 3, 0), (Rgba{136, 136, 136, 136}));
}

TEST(GxTexture, IntensityAlphaFormats) {
    std::vector<uint8_t> ia4(32, 0);
    ia4[0] = 0x3C;  // alpha 3, intensity 12
    EXPECT_EQ(pixel(decode(texfmt::kIA4, 8, 4, ia4), 8, 0, 0), (Rgba{0xCC, 0xCC, 0xCC, 0x33}));

    std::vector<uint8_t> ia8(32, 0);
    ia8[2] = 0x80;  // second texel: alpha first, then intensity
    ia8[3] = 0x40;
    EXPECT_EQ(pixel(decode(texfmt::kIA8, 4, 4, ia8), 4, 1, 0), (Rgba{0x40, 0x40, 0x40, 0x80}));
}

TEST(GxTexture, DirectColorFormats) {
    std::vector<uint8_t> rgb565 = {0xF8, 0x00, 0x07, 0xE0, 0x00, 0x1F, 0x84, 0x10};
    rgb565.resize(32);
    const auto a = decode(texfmt::kRGB565, 4, 4, rgb565);
    EXPECT_EQ(pixel(a, 4, 0, 0), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(pixel(a, 4, 1, 0), (Rgba{0, 255, 0, 255}));
    EXPECT_EQ(pixel(a, 4, 2, 0), (Rgba{0, 0, 255, 255}));
    EXPECT_EQ(pixel(a, 4, 3, 0), (Rgba{132, 130, 132, 255}));  // 5/6-bit channels replicate their top bits

    // RGB5A3: the top bit selects opaque RGB555 or 3-bit alpha with RGB444.
    std::vector<uint8_t> rgb5a3 = {0xFC, 0x00, 0x7F, 0x00, 0x30, 0x8F, 0x00, 0x00};
    rgb5a3.resize(32);
    const auto b = decode(texfmt::kRGB5A3, 4, 4, rgb5a3);
    EXPECT_EQ(pixel(b, 4, 0, 0), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(pixel(b, 4, 1, 0), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(pixel(b, 4, 2, 0), (Rgba{0, 136, 255, 109}));
    EXPECT_EQ(pixel(b, 4, 3, 0), (Rgba{0, 0, 0, 0}));

    // RGBA8 tiles hold the AR pairs of all 16 texels, then their GB pairs.
    std::vector<uint8_t> rgba8(64, 0);
    rgba8[2 * 5] = 0x11;      // texel 5 (x 1, y 1): A
    rgba8[2 * 5 + 1] = 0x22;  // R
    rgba8[32 + 2 * 5] = 0x33;
    rgba8[32 + 2 * 5 + 1] = 0x44;
    EXPECT_EQ(pixel(decode(texfmt::kRGBA8, 4, 4, rgba8), 4, 1, 1), (Rgba{0x22, 0x33, 0x44, 0x11}));
}

TEST(GxTexture, CmprDecodesFourSubBlocksPerTile) {
    std::vector<uint8_t> src(32, 0);
    // Sub-block 0 (top left): red > blue, so four opaque colors; row 0 uses indices 0, 1, 2, 3.
    src[0] = 0xF8, src[1] = 0x00, src[2] = 0x00, src[3] = 0x1F, src[4] = 0x1B;
    // Sub-block 1 (top right): c0 <= c1, so index 2 is the midpoint and index 3 transparent.
    src[8] = 0x00, src[9] = 0x1F, src[10] = 0xF8, src[11] = 0x00, src[12] = 0xBF;
    const auto image = decode(texfmt::kCMPR, 8, 8, src);
    EXPECT_EQ(pixel(image, 8, 0, 0), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(pixel(image, 8, 1, 0), (Rgba{0, 0, 255, 255}));
    EXPECT_EQ(pixel(image, 8, 2, 0), (Rgba{170, 0, 85, 255}));
    EXPECT_EQ(pixel(image, 8, 3, 0), (Rgba{85, 0, 170, 255}));
    EXPECT_EQ(pixel(image, 8, 4, 0), (Rgba{127, 0, 127, 255}));
    EXPECT_EQ(pixel(image, 8, 5, 0), (Rgba{0, 0, 0, 0}));
    EXPECT_EQ(pixel(image, 8, 0, 1), (Rgba{255, 0, 0, 255}));  // row 1 is all index 0
}

TEST(GxTexture, PaletteFormatsLookUpTheTlut) {
    const std::vector<uint8_t> tlut = {0xF8, 0x00, 0x07, 0xE0, 0x00, 0x1F};  // red, green, blue (RGB565)
    std::vector<uint8_t> c4(32, 0);
    c4[0] = 0x12;  // texels 0 and 1: entries 1 and 2
    const auto a = decode(texfmt::kC4, 8, 8, c4, tlut, tlutfmt::kRGB565);
    EXPECT_EQ(pixel(a, 8, 0, 0), (Rgba{0, 255, 0, 255}));
    EXPECT_EQ(pixel(a, 8, 1, 0), (Rgba{0, 0, 255, 255}));
    EXPECT_EQ(pixel(a, 8, 2, 0), (Rgba{255, 0, 0, 255}));

    std::vector<uint8_t> c8(32, 0);
    c8[3] = 1;
    const std::vector<uint8_t> ia_tlut = {0x00, 0x00, 0x80, 0x40};  // entry 1: alpha 0x80, intensity 0x40
    EXPECT_EQ(pixel(decode(texfmt::kC8, 8, 4, c8, ia_tlut, tlutfmt::kIA8), 8, 3, 0), (Rgba{0x40, 0x40, 0x40, 0x80}));

    std::vector<uint8_t> c14(32, 0);
    c14[0] = 0xC0;  // the top two bits are not part of the index
    c14[1] = 0x02;
    EXPECT_EQ(pixel(decode(texfmt::kC14X2, 4, 4, c14, tlut, tlutfmt::kRGB565), 4, 0, 0), (Rgba{0, 0, 255, 255}));
}
