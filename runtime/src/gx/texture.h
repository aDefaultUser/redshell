#pragma once

// Decoders from GX tiled texture formats in guest memory to linear RGBA8, and the
// encoders EFB copies write guest memory with.

#include <cstdint>

namespace redshell::gx {

namespace texfmt {
inline constexpr uint32_t kI4 = 0;
inline constexpr uint32_t kI8 = 1;
inline constexpr uint32_t kIA4 = 2;
inline constexpr uint32_t kIA8 = 3;
inline constexpr uint32_t kRGB565 = 4;
inline constexpr uint32_t kRGB5A3 = 5;
inline constexpr uint32_t kRGBA8 = 6;
inline constexpr uint32_t kC4 = 8;
inline constexpr uint32_t kC8 = 9;
inline constexpr uint32_t kC14X2 = 10;
inline constexpr uint32_t kCMPR = 14;
}  // namespace texfmt

namespace tlutfmt {
inline constexpr uint32_t kIA8 = 0;
inline constexpr uint32_t kRGB565 = 1;
inline constexpr uint32_t kRGB5A3 = 2;
}  // namespace tlutfmt

// The texels one tile of a format covers and the bytes it takes.
struct TextureTile {
    uint32_t width, height, bytes;
};
TextureTile texture_tile(uint32_t format);

bool is_valid_texture_format(uint32_t format);
bool is_palette_format(uint32_t format);
// Palette entries a color-indexed format addresses (16, 256 or 16384); 0 otherwise.
uint32_t palette_entries(uint32_t format);
// Bytes one level of a width x height texture occupies (whole tiles).
uint32_t texture_byte_size(uint32_t format, uint32_t width, uint32_t height);

// Decodes one level into `dst` (width * height RGBA8, rows top to bottom). `src` holds
// texture_byte_size() bytes; `tlut` holds the big-endian palette for C4/C8/C14X2.
void decode_texture(uint32_t format, uint32_t width, uint32_t height, const uint8_t* src, const uint8_t* tlut,
                    uint32_t tlut_format, uint8_t* dst);

// The texture format an EFB copy in copy format `copy_format` (bits 4-6 and 3 of BP 0x52)
// is stored as: I4, I8, IA4, IA8, RGB565, RGB5A3 or RGBA8; UINT32_MAX for the copy formats
// with no layout.
uint32_t copy_texture_format(uint32_t copy_format);

// Encodes width x height RGBA8 texels (rows top to bottom) into texture_byte_size() bytes
// of tiles of `format`, one of copy_texture_format()'s. Intensity formats take the red
// channel; texels past the edges of partial tiles are zero. False for other formats.
bool encode_texture(uint32_t format, uint32_t width, uint32_t height, const uint8_t* src, uint8_t* dst);

}  // namespace redshell::gx
