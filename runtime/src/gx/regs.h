#pragma once

// Raw GX register state: the command processor (CP) vertex descriptors, the
// transform unit (XF) memory and registers, and the blitting processor (BP)
// registers that configure rasterization, texturing, TEV and pixel engine.
// The decoder writes these exactly as the guest sends them; everything that
// interprets them reads the same raw values.

#include <array>
#include <bit>
#include <cstdint>
#include <vector>

namespace redshell::gx {

// Extracts `count` bits starting at bit `shift`.
constexpr uint32_t bits(uint32_t value, unsigned shift, unsigned count) {
    return (value >> shift) & ((1u << count) - 1u);
}

namespace cp {
inline constexpr uint8_t kMatIndexA = 0x30;
inline constexpr uint8_t kMatIndexB = 0x40;
inline constexpr uint8_t kVcdLo = 0x50;
inline constexpr uint8_t kVcdHi = 0x60;
inline constexpr uint8_t kVatA = 0x70;
inline constexpr uint8_t kVatB = 0x80;
inline constexpr uint8_t kVatC = 0x90;
inline constexpr uint8_t kArrayBase = 0xA0;
inline constexpr uint8_t kArrayStride = 0xB0;
// Array slots: position, normal, two colors, eight texture coordinates, then the
// four arrays the indexed XF loads (0x20/0x28/0x30/0x38) read from.
inline constexpr int kArrayPosition = 0;
inline constexpr int kArrayNormal = 1;
inline constexpr int kArrayColor0 = 2;
inline constexpr int kArrayTex0 = 4;
inline constexpr int kArrayXfA = 12;
}  // namespace cp

namespace xf {
inline constexpr uint32_t kMemSize = 0x800;  // matrices 0x000-0x0FF, normals 0x400, post 0x500, lights 0x600
inline constexpr uint32_t kNormalMatrices = 0x400;
inline constexpr uint32_t kPostMatrices = 0x500;
inline constexpr uint32_t kLights = 0x600;
inline constexpr uint32_t kRegBase = 0x1000;
inline constexpr uint32_t kRegCount = 0x60;
// Register offsets from 0x1000.
inline constexpr uint32_t kNumColors = 0x09;
inline constexpr uint32_t kAmbient0 = 0x0A;
inline constexpr uint32_t kMaterial0 = 0x0C;
inline constexpr uint32_t kColorControl0 = 0x0E;
inline constexpr uint32_t kAlphaControl0 = 0x10;
inline constexpr uint32_t kDualTex = 0x12;
inline constexpr uint32_t kMatIndexA = 0x18;
inline constexpr uint32_t kMatIndexB = 0x19;
inline constexpr uint32_t kViewport = 0x1A;    // scale x, y, z, offset x, y, z
inline constexpr uint32_t kProjection = 0x20;  // six parameters and the type
inline constexpr uint32_t kNumTexGens = 0x3F;
inline constexpr uint32_t kTexGen0 = 0x40;
inline constexpr uint32_t kPostTex0 = 0x50;
}  // namespace xf

namespace bp {
inline constexpr uint8_t kGenMode = 0x00;
inline constexpr uint8_t kIndMatrix = 0x06;  // three registers per matrix, three matrices
inline constexpr uint8_t kIndImask = 0x0F;
inline constexpr uint8_t kIndCmd0 = 0x10;  // one per TEV stage
inline constexpr uint8_t kScissorTopLeft = 0x20;
inline constexpr uint8_t kScissorBottomRight = 0x21;
inline constexpr uint8_t kLinePointSize = 0x22;
inline constexpr uint8_t kIndScale0 = 0x25;
inline constexpr uint8_t kIndScale1 = 0x26;
inline constexpr uint8_t kIndRef = 0x27;
inline constexpr uint8_t kTevOrder0 = 0x28;  // one per pair of stages
inline constexpr uint8_t kSuSize0 = 0x30;    // SU_SSIZE / SU_TSIZE pairs, one pair per texture coordinate
inline constexpr uint8_t kZMode = 0x40;
inline constexpr uint8_t kBlendMode = 0x41;
inline constexpr uint8_t kConstantAlpha = 0x42;
inline constexpr uint8_t kPeControl = 0x43;
inline constexpr uint8_t kDrawDone = 0x45;
inline constexpr uint8_t kToken = 0x47;
inline constexpr uint8_t kTokenInterrupt = 0x48;
inline constexpr uint8_t kCopySource = 0x49;
inline constexpr uint8_t kCopySize = 0x4A;
inline constexpr uint8_t kCopyDest = 0x4B;
inline constexpr uint8_t kCopyStride = 0x4D;
inline constexpr uint8_t kCopyYScale = 0x4E;
inline constexpr uint8_t kClearAR = 0x4F;
inline constexpr uint8_t kClearGB = 0x50;
inline constexpr uint8_t kClearZ = 0x51;
inline constexpr uint8_t kCopyExecute = 0x52;
inline constexpr uint8_t kCopyFilter0 = 0x53;  // vertical copy filter coefficients 0-3
inline constexpr uint8_t kCopyFilter1 = 0x54;  // coefficients 4-6
inline constexpr uint8_t kScissorOffset = 0x59;
inline constexpr uint8_t kLoadTlut0 = 0x64;
inline constexpr uint8_t kLoadTlut1 = 0x65;
inline constexpr uint8_t kTexInvalidate = 0x66;
inline constexpr uint8_t kTexMode0 = 0x80;
inline constexpr uint8_t kTexMode1 = 0x84;
inline constexpr uint8_t kTexImage0 = 0x88;
inline constexpr uint8_t kTexImage3 = 0x94;
inline constexpr uint8_t kTexTlut = 0x98;
inline constexpr uint8_t kTevColor0 = 0xC0;  // color/alpha combiner pairs, 16 stages
inline constexpr uint8_t kTevRegister0 = 0xE0;
inline constexpr uint8_t kFog0 = 0xEE;
inline constexpr uint8_t kFogColor = 0xF2;
inline constexpr uint8_t kAlphaCompare = 0xF3;
inline constexpr uint8_t kZTexBias = 0xF4;
inline constexpr uint8_t kZTexMode = 0xF5;  // type (bits 0-1) and operation (bits 2-3)
inline constexpr uint8_t kTevKSel0 = 0xF6;
inline constexpr uint8_t kMask = 0xFE;

// Texture map registers: maps 0-3 follow `base`, maps 4-7 follow `base + 0x20`.
constexpr uint8_t texture_reg(uint8_t base, int map) {
    return static_cast<uint8_t>(base + (map & 3) + (map >= 4 ? 0x20 : 0));
}
}  // namespace bp

// Primitive types (opcode bits 3-6).
enum class Primitive : uint8_t {
    Quads = 0,
    Quads2 = 1,
    Triangles = 2,
    TriangleStrip = 3,
    TriangleFan = 4,
    Lines = 5,
    LineStrip = 6,
    Points = 7,
};

struct Registers {
    // CP.
    uint32_t mat_index_a = 0;
    uint32_t mat_index_b = 0;
    uint32_t vcd_lo = 0;
    uint32_t vcd_hi = 0;
    std::array<uint32_t, 8> vat_a{};
    std::array<uint32_t, 8> vat_b{};
    std::array<uint32_t, 8> vat_c{};
    std::array<uint32_t, 16> array_base{};
    std::array<uint32_t, 16> array_stride{};

    // XF.
    std::array<uint32_t, xf::kMemSize> xf_mem{};
    std::array<uint32_t, xf::kRegCount> xf{};
    float xf_float(uint32_t address) const { return std::bit_cast<float>(xf_mem[address & (xf::kMemSize - 1)]); }
    float xf_reg_float(uint32_t reg) const { return std::bit_cast<float>(xf[reg]); }

    // BP (24-bit values).
    std::array<uint32_t, 256> bp{};
    // TEV registers 0xE0-0xE7 hold either a color register or a konst color, chosen by
    // bit 23 of each write; both banks are kept (index: 2 * register + {0: RA, 1: BG}).
    std::array<uint32_t, 8> tev_color{};
    std::array<uint32_t, 8> tev_konst{};

    // Palettes loaded into TMEM by BP 0x64/0x65, addressed in 512-byte units.
    std::vector<uint8_t> tlut_mem = std::vector<uint8_t>(1024 * 512);
};

}  // namespace redshell::gx
