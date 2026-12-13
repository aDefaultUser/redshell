#include "table_trig.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace native::course::trig {
namespace {

struct Row {
    float sine, cosine, sineStep, cosineStep;
};

const std::array<Row, 256>& rows() {
    static const auto table = [] {
        std::array<Row, 256> result{};
        const auto round6 = [](double x) { return static_cast<float>(std::round(x * 1e6) / 1e6); };
        for (unsigned i = 0; i < result.size(); ++i) {
            const double a = i * std::numbers::pi / 128, b = (i + 1) * std::numbers::pi / 128;
            result[i] = {round6(std::sin(a)), round6(std::cos(a)), round6(std::sin(b) - std::sin(a)),
                         round6(std::cos(b) - std::cos(a))};
        }
        return result;
    }();
    return table;
}

// The row is the low byte of the magnitude stored as a saturated, truncated halfword, and the
// remainder interpolates within it.
struct Cell {
    const Row& row;
    float fraction;
};

Cell cell(float index) {
    float x = std::abs(index);
    while (x > 65536.f) x -= 65536.f;
    const auto whole = static_cast<std::uint16_t>(std::min(x, 65535.f));
    return {rows()[whole & 255], x - float(whole)};
}

}  // namespace

float sinIndex(float index) {
    const auto [row, fraction] = cell(index);
    const float value = row.sine + fraction * row.sineStep;
    return index < 0 ? -value : value;
}

float cosIndex(float index) {
    const auto [row, fraction] = cell(index);
    return row.cosine + fraction * row.cosineStep;
}

std::array<float, 2> sinCosIndex(float index) {
    const auto [row, fraction] = cell(index);
    const float sine = std::fma(fraction, row.sineStep, row.sine);
    return {index < 0 ? -sine : sine, std::fma(fraction, row.cosineStep, row.cosine)};
}

}  // namespace native::course::trig
