#include "gx/texture.h"

#include <cstring>

namespace redshell::gx {
namespace {

struct Tile {
    uint32_t width, height, bytes;
};

Tile tile_of(uint32_t format) {
    switch (format) {
        case texfmt::kI4:
        case texfmt::kC4:
        case texfmt::kCMPR: return {8, 8, 32};
        case texfmt::kI8:
        case texfmt::kIA4:
        case texfmt::kC8: return {8, 4, 32};
        case texfmt::kRGBA8: return {4, 4, 64};
        default: return {4, 4, 32};  // IA8, RGB565, RGB5A3, C14X2
    }
}

uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }

void put(uint8_t* p, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    p[0] = r, p[1] = g, p[2] = b, p[3] = a;
}

uint8_t expand5(uint32_t v) { return static_cast<uint8_t>(v << 3 | v >> 2); }
uint8_t expand6(uint32_t v) { return static_cast<uint8_t>(v << 2 | v >> 4); }
uint8_t expand4(uint32_t v) { return static_cast<uint8_t>(v * 17); }
uint8_t expand3(uint32_t v) { return static_cast<uint8_t>(v << 5 | v << 2 | v >> 1); }

void rgb565(uint16_t v, uint8_t* out) { put(out, expand5(v >> 11), expand6((v >> 5) & 63), expand5(v & 31), 255); }

void rgb5a3(uint16_t v, uint8_t* out) {
    if (v & 0x8000) {
        put(out, expand5((v >> 10) & 31), expand5((v >> 5) & 31), expand5(v & 31), 255);
    } else {
        put(out, expand4((v >> 8) & 15), expand4((v >> 4) & 15), expand4(v & 15), expand3((v >> 12) & 7));
    }
}

void palette_color(uint32_t tlut_format, uint16_t v, uint8_t* out) {
    switch (tlut_format) {
        case tlutfmt::kIA8: put(out, v & 0xFF, v & 0xFF, v & 0xFF, v >> 8); break;
        case tlutfmt::kRGB565: rgb565(v, out); break;
        default: rgb5a3(v, out); break;
    }
}

// Writes one 4x4 DXT1-style sub-block of a CMPR tile.
void decode_cmpr_block(const uint8_t* src, uint8_t* dst, uint32_t stride, uint32_t max_x, uint32_t max_y) {
    const uint16_t c0 = be16(src), c1 = be16(src + 2);
    uint8_t palette[4][4];
    rgb565(c0, palette[0]);
    rgb565(c1, palette[1]);
    for (int i = 0; i < 3; ++i) {
        if (c0 > c1) {
            palette[2][i] = static_cast<uint8_t>((2 * palette[0][i] + palette[1][i]) / 3);
            palette[3][i] = static_cast<uint8_t>((palette[0][i] + 2 * palette[1][i]) / 3);
        } else {
            palette[2][i] = static_cast<uint8_t>((palette[0][i] + palette[1][i]) / 2);
            palette[3][i] = 0;
        }
    }
    palette[2][3] = 255;
    palette[3][3] = c0 > c1 ? 255 : 0;
    for (uint32_t y = 0; y < 4 && y < max_y; ++y) {
        const uint8_t row = src[4 + y];
        for (uint32_t x = 0; x < 4 && x < max_x; ++x) {
            std::memcpy(dst + y * stride + x * 4, palette[(row >> (6 - 2 * x)) & 3], 4);
        }
    }
}

}  // namespace

bool is_valid_texture_format(uint32_t format) {
    return format <= texfmt::kRGBA8 || format == texfmt::kC4 || format == texfmt::kC8 || format == texfmt::kC14X2 ||
           format == texfmt::kCMPR;
}

bool is_palette_format(uint32_t format) {
    return format == texfmt::kC4 || format == texfmt::kC8 || format == texfmt::kC14X2;
}

uint32_t palette_entries(uint32_t format) {
    switch (format) {
        case texfmt::kC4: return 16;
        case texfmt::kC8: return 256;
        case texfmt::kC14X2: return 16384;
        default: return 0;
    }
}

uint32_t texture_byte_size(uint32_t format, uint32_t width, uint32_t height) {
    const Tile tile = tile_of(format);
    return ((width + tile.width - 1) / tile.width) * ((height + tile.height - 1) / tile.height) * tile.bytes;
}

void decode_texture(uint32_t format, uint32_t width, uint32_t height, const uint8_t* src, const uint8_t* tlut,
                    uint32_t tlut_format, uint8_t* dst) {
    const Tile tile = tile_of(format);
    const uint32_t stride = width * 4;
    const uint32_t tiles_x = (width + tile.width - 1) / tile.width;
    const uint32_t tiles_y = (height + tile.height - 1) / tile.height;

    for (uint32_t ty = 0; ty < tiles_y; ++ty) {
        for (uint32_t tx = 0; tx < tiles_x; ++tx) {
            const uint8_t* block = src + (ty * tiles_x + tx) * tile.bytes;
            const uint32_t x0 = tx * tile.width, y0 = ty * tile.height;
            if (format == texfmt::kCMPR) {
                for (uint32_t sub = 0; sub < 4; ++sub) {
                    const uint32_t sx = x0 + (sub & 1) * 4, sy = y0 + (sub >> 1) * 4;
                    if (sx >= width || sy >= height) continue;
                    decode_cmpr_block(block + 8 * sub, dst + sy * stride + sx * 4, stride, width - sx, height - sy);
                }
                continue;
            }
            for (uint32_t py = 0; py < tile.height; ++py) {
                const uint32_t y = y0 + py;
                for (uint32_t px = 0; px < tile.width; ++px) {
                    const uint32_t x = x0 + px;
                    const uint32_t i = py * tile.width + px;  // texel index within the tile
                    uint8_t texel[4];
                    switch (format) {
                        case texfmt::kI4: {
                            const uint8_t v = expand4((block[i / 2] >> (i % 2 ? 0 : 4)) & 15);
                            put(texel, v, v, v, v);
                            break;
                        }
                        case texfmt::kI8: put(texel, block[i], block[i], block[i], block[i]); break;
                        case texfmt::kIA4: {
                            const uint8_t intensity = expand4(block[i] & 15);
                            put(texel, intensity, intensity, intensity, expand4(block[i] >> 4));
                            break;
                        }
                        case texfmt::kIA8:
                            put(texel, block[2 * i + 1], block[2 * i + 1], block[2 * i + 1], block[2 * i]);
                            break;
                        case texfmt::kRGB565: rgb565(be16(block + 2 * i), texel); break;
                        case texfmt::kRGB5A3: rgb5a3(be16(block + 2 * i), texel); break;
                        case texfmt::kRGBA8:
                            // The first 32 bytes hold AR pairs, the next 32 GB pairs.
                            put(texel, block[2 * i + 1], block[32 + 2 * i], block[32 + 2 * i + 1], block[2 * i]);
                            break;
                        case texfmt::kC4: {
                            const uint32_t index = (block[i / 2] >> (i % 2 ? 0 : 4)) & 15;
                            palette_color(tlut_format, be16(tlut + 2 * index), texel);
                            break;
                        }
                        case texfmt::kC8: palette_color(tlut_format, be16(tlut + 2 * block[i]), texel); break;
                        case texfmt::kC14X2: {
                            const uint32_t index = be16(block + 2 * i) & 0x3FFF;
                            palette_color(tlut_format, be16(tlut + 2 * index), texel);
                            break;
                        }
                        default: put(texel, 255, 0, 255, 255); break;
                    }
                    if (x < width && y < height) std::memcpy(dst + y * stride + x * 4, texel, 4);
                }
            }
        }
    }
}

}  // namespace redshell::gx
