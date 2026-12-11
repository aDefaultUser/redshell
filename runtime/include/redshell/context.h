#pragma once

// Guest CPU state for the PowerPC 750CL (Broadway).

#include <array>
#include <bit>
#include <cstdint>

namespace redshell {

// Bits inside one 4-bit condition register field.
inline constexpr uint8_t CR_LT = 8;
inline constexpr uint8_t CR_GT = 4;
inline constexpr uint8_t CR_EQ = 2;
inline constexpr uint8_t CR_SO = 1;

// Rounds to single precision (the result of every single-precision operation).
inline double round_single(double value) { return static_cast<double>(static_cast<float>(value)); }

// A floating-point register: ps0 is the classic FPR value, ps1 the second paired-single slot.
struct Fpr {
    double ps0 = 0.0;
    double ps1 = 0.0;

    // Single-precision results (fadds, frsp, ...) are written to both slots on Broadway.
    void set_single(double value) { ps0 = ps1 = round_single(value); }
    // lfs loads the converted value into both slots.
    void load_single(float value) { ps0 = ps1 = static_cast<double>(value); }
    void set_pair(double p0, double p1) {
        ps0 = p0;
        ps1 = p1;
    }
    void set_pair_single(double p0, double p1) {
        ps0 = round_single(p0);
        ps1 = round_single(p1);
    }
    uint64_t bits() const { return std::bit_cast<uint64_t>(ps0); }
    void set_bits(uint64_t raw) { ps0 = std::bit_cast<double>(raw); }
    uint32_t low_word() const { return static_cast<uint32_t>(bits()); }
};

struct PpcContext {
    std::array<uint32_t, 32> r{};
    std::array<Fpr, 32> f{};
    // CR as eight 4-bit fields; cr[0] is the most significant.
    std::array<uint8_t, 8> cr{};
    uint32_t lr = 0;
    uint32_t ctr = 0;
    uint8_t xer_so = 0;
    uint8_t xer_ov = 0;
    uint8_t xer_ca = 0;
    uint8_t xer_byte_count = 0;
    uint32_t fpscr = 0;
    uint32_t msr = 0;
    std::array<uint32_t, 8> gqr{};
    std::array<uint32_t, 16> sr{};
    // Added to the host-derived time base so guest writes to TBL/TBU stick.
    int64_t timebase_offset = 0;
    uint32_t reservation_address = 0;
    bool reservation_valid = false;
    // Not guest state: set by a hook entered with `bl` that leaves with a plain `b` into
    // its caller, so the lifted caller resumes there while LR keeps its value.
    uint32_t branch_return = 0;

    void update_cr0(uint32_t result) {
        const auto value = static_cast<int32_t>(result);
        cr[0] = static_cast<uint8_t>((value < 0 ? CR_LT : value > 0 ? CR_GT : CR_EQ) | (xer_so ? CR_SO : 0));
    }
    // Rc=1 floating-point forms copy FPSCR[FX, FEX, VX, OX] into CR1.
    void update_cr1() { cr[1] = static_cast<uint8_t>(fpscr >> 28); }

    // Condition register bit access using PowerPC numbering (bit 0 = cr0[LT]).
    bool crbit(uint32_t bit) const { return (cr[bit / 4] >> (3 - bit % 4)) & 1; }
    void set_crbit(uint32_t bit, bool value) {
        const auto mask = static_cast<uint8_t>(8 >> (bit % 4));
        cr[bit / 4] = static_cast<uint8_t>(value ? cr[bit / 4] | mask : cr[bit / 4] & ~mask);
    }

    uint32_t cr_word() const {
        uint32_t word = 0;
        for (int i = 0; i < 8; ++i) word |= static_cast<uint32_t>(cr[i] & 0xF) << (28 - 4 * i);
        return word;
    }
    // mtcrf: field i is updated when bit (0x80 >> i) of the mask is set.
    void set_cr_word(uint32_t word, uint32_t field_mask) {
        for (int i = 0; i < 8; ++i) {
            if (field_mask & (0x80u >> i)) cr[i] = static_cast<uint8_t>((word >> (28 - 4 * i)) & 0xF);
        }
    }

    uint32_t xer_word() const {
        return (uint32_t{xer_so} << 31) | (uint32_t{xer_ov} << 30) | (uint32_t{xer_ca} << 29) | xer_byte_count;
    }
    void set_xer_word(uint32_t word) {
        xer_so = (word >> 31) & 1;
        xer_ov = (word >> 30) & 1;
        xer_ca = (word >> 29) & 1;
        xer_byte_count = word & 0x7F;
    }
};

}  // namespace redshell
