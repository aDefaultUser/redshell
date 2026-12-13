#pragma once

#include <array>

namespace native::course::trig {

// nw4r::math's indexed trigonometry with 256 table rows per turn (0x80248010). An index is
// radians times 128 / pi. Each row holds sine, cosine and their steps to the next row, all
// rounded separately to six decimals, and every row matches the supplied PAL table.
float sinIndex(float index);                     // SinFIdx: separate multiply and add
float cosIndex(float index);                     // CosFIdx
std::array<float, 2> sinCosIndex(float index);   // SinCosFIdx: one fused paired-single madd
// Atan2FIdx (0x800853C0): the angle of (x, y) in indices, from the 32-step arctangent table.
float atan2Index(float y, float x);

constexpr float indexPerRadian = 40.7436637878418f;  // 128 / pi as a single

}  // namespace native::course::trig
