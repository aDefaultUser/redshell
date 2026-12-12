// GX texture decoding: tile layouts and texel formats, checked against the
// formats' bit layouts on small hand-built textures; and the encoding of EFB copies
// written back to guest memory.
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "gx/tev.h"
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

TEST(GxTexture, CopyFormatsMapToTheirTextureLayouts) {
    const std::array<uint32_t, 16> expected = {
        texfmt::kI4,  texfmt::kI8,  texfmt::kIA4, texfmt::kIA8, texfmt::kRGB565, texfmt::kRGB5A3,
        texfmt::kRGBA8, texfmt::kI8, texfmt::kI8, texfmt::kI8, texfmt::kI8,     texfmt::kIA8,
        texfmt::kIA8, UINT32_MAX,   UINT32_MAX,   UINT32_MAX};
    for (uint32_t format = 0; format < 16; ++format) {
        EXPECT_EQ(copy_texture_format(format), expected[format]) << "copy format " << format;
    }
    std::vector<uint8_t> out(32);
    const std::vector<uint8_t> texel(4 * 8 * 8);
    EXPECT_FALSE(encode_texture(texfmt::kCMPR, 8, 8, texel.data(), out.data()));
    EXPECT_FALSE(encode_texture(texfmt::kC8, 8, 4, texel.data(), out.data()));
}

// Every layout decodes back what it encoded, for texels it can represent exactly, across
// partial tiles (whose missing texels encode as zero).
TEST(GxTexture, EncodedCopiesDecodeToTheSameTexels) {
    struct Case {
        uint32_t format;
        Rgba a, b;  // a checkerboard of two representable texels
    };
    const Case cases[] = {
        {texfmt::kI4, {0x77, 0x77, 0x77, 0x77}, {0xFF, 0xFF, 0xFF, 0xFF}},
        {texfmt::kI8, {0x12, 0x12, 0x12, 0x12}, {0xED, 0xED, 0xED, 0xED}},
        {texfmt::kIA4, {0x33, 0x33, 0x33, 0xCC}, {0xFF, 0xFF, 0xFF, 0x00}},
        {texfmt::kIA8, {0x12, 0x12, 0x12, 0x34}, {0xAB, 0xAB, 0xAB, 0xCD}},
        {texfmt::kRGB565, {0xFF, 0x00, 0x84, 0xFF}, {0x08, 0x82, 0xFF, 0xFF}},
        {texfmt::kRGB5A3, {0xFF, 0x00, 0x84, 0xFF}, {0x11, 0x22, 0x33, 0x92}},  // opaque RGB555, ARGB3444
        {texfmt::kRGBA8, {0x12, 0x34, 0x56, 0x78}, {0x9A, 0xBC, 0xDE, 0xF0}},
    };
    constexpr uint32_t kWidth = 13, kHeight = 9;
    for (const Case& c : cases) {
        std::vector<uint8_t> image(kWidth * kHeight * 4);
        for (uint32_t y = 0; y < kHeight; ++y) {
            for (uint32_t x = 0; x < kWidth; ++x) {
                const Rgba& t = (x + y) % 2 ? c.b : c.a;
                std::copy(t.begin(), t.end(), image.begin() + (y * kWidth + x) * 4);
            }
        }
        std::vector<uint8_t> tiles(texture_byte_size(c.format, kWidth, kHeight), 0xCD);
        ASSERT_TRUE(encode_texture(c.format, kWidth, kHeight, image.data(), tiles.data())) << c.format;
        EXPECT_EQ(decode(c.format, kWidth, kHeight, tiles), image) << "format " << c.format;
        // A tile row's texels past the right edge, decoded as a wider texture, are zero
        // (which RGB565 reads as opaque black).
        const TextureTile tile = texture_tile(c.format);
        const uint32_t padded = (kWidth + tile.width - 1) / tile.width * tile.width;
        const auto wide = decode(c.format, padded, tile.height, tiles);
        const Rgba zero = c.format == texfmt::kRGB565 ? Rgba{0, 0, 0, 255} : Rgba{0, 0, 0, 0};
        EXPECT_EQ(pixel(wide, padded, padded - 1, 0), zero) << "format " << c.format;
    }
}

TEST(GxTexture, EncodersQuantizeLikeTheFormats) {
    const std::vector<uint8_t> texel = {0x40, 0x80, 0xC0, 0xA0};
    std::vector<uint8_t> out(64);
    ASSERT_TRUE(encode_texture(texfmt::kRGB565, 1, 1, texel.data(), out.data()));
    EXPECT_EQ(out[0] << 8 | out[1], 0x4418);  // 01000 100000 11000
    ASSERT_TRUE(encode_texture(texfmt::kRGB5A3, 1, 1, texel.data(), out.data()));
    EXPECT_EQ(out[0] << 8 | out[1], 0x548C);  // alpha 5 of 7, then 4-bit r, g, b
    ASSERT_TRUE(encode_texture(texfmt::kIA4, 1, 1, texel.data(), out.data()));
    EXPECT_EQ(out[0], 0xA4);
    ASSERT_TRUE(encode_texture(texfmt::kI4, 1, 1, texel.data(), out.data()));
    EXPECT_EQ(out[0], 0x40);  // the first texel is the high nibble
}

// A copy's texels as the TEV shader samples them (see convert() in shaders.cpp).
TEST(GxTexture, CopyTexelConversionsMatchTheShader) {
    auto convert = [](int32_t mode, Rgba t) {
        convert_copy_texel(mode, t.data());
        return t;
    };
    const Rgba c = {0x40, 0x80, 0xC0, 0xA0};
    // Y = 0.257 r + 0.504 g + 0.098 b + 16 = 115.776
    EXPECT_EQ(convert(kConvertIntensity, c), (Rgba{116, 116, 116, 116}));
    EXPECT_EQ(convert(kConvertIntensityAlpha, c), (Rgba{116, 116, 116, 0xA0}));
    EXPECT_EQ(convert(kConvertIntensity, (Rgba{255, 255, 255, 0})), (Rgba{235, 235, 235, 235}));  // video white
    EXPECT_EQ(convert(kConvertNone, c), c);
    EXPECT_EQ(convert(kConvertOpaque, c), (Rgba{0x40, 0x80, 0xC0, 0xFF}));
    EXPECT_EQ(convert(kConvertRed, c), (Rgba{0x40, 0x40, 0x40, 0x40}));
    EXPECT_EQ(convert(kConvertRedAlpha, c), (Rgba{0x40, 0x40, 0x40, 0xA0}));
    EXPECT_EQ(convert(kConvertAlpha, c), (Rgba{0xA0, 0xA0, 0xA0, 0xA0}));
    EXPECT_EQ(convert(kConvertGreen, c), (Rgba{0x80, 0x80, 0x80, 0x80}));
    EXPECT_EQ(convert(kConvertBlue, c), (Rgba{0xC0, 0xC0, 0xC0, 0xC0}));
    EXPECT_EQ(convert(kConvertRG, c), (Rgba{0x40, 0x40, 0x40, 0x80}));
    EXPECT_EQ(convert(kConvertGB, c), (Rgba{0x80, 0x80, 0x80, 0xC0}));
    const Rgba z = {0x12, 0x34, 0x56, 0xFF};  // depth 0x123456
    EXPECT_EQ(convert(kConvertZ16, z), (Rgba{0x34, 0x34, 0x34, 0x12}));
    EXPECT_EQ(convert(kConvertZ16L, z), (Rgba{0x56, 0x56, 0x56, 0x34}));
}
