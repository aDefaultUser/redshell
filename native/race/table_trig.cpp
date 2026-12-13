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

// Arctangent from 0 to 1 in 32 steps, in indices, and the step to the next row. Every row
// matches the supplied PAL table (0x80274148).
struct Slope {
    float angle, step;
};

const std::array<Slope, 33>& slopes() {
    static const auto table = [] {
        std::array<Slope, 33> result{};
        const auto at = [](unsigned i) { return std::atan(i / 32.) * (128 / std::numbers::pi); };
        for (unsigned i = 0; i < result.size(); ++i) result[i] = {float(at(i)), float(at(i + 1) - at(i))};
        return result;
    }();
    return table;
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

// The octant's offset plus or minus the arctangent of the smaller magnitude over the larger. The
// ratio times 32 is stored as a truncated halfword, which picks the row.
float atan2Index(float y, float x) {
    if (x == 0 && y == 0) return 0;
    float offset = 0, small, large;
    bool subtract;
    if (x >= 0) {
        if (y >= 0) {
            if (x >= y) small = y, large = x, subtract = false;
            else small = x, large = y, offset = 64, subtract = true;
        } else if (x >= -y) {
            small = -y, large = x, subtract = true;
        } else {
            small = x, large = -y, offset = -64, subtract = false;
        }
    } else if (y >= 0) {
        if (-x >= y) small = y, large = -x, offset = 128, subtract = true;
        else small = -x, large = y, offset = 64, subtract = false;
    } else if (-x >= -y) {
        small = -y, large = -x, offset = -128, subtract = false;
    } else {
        small = -x, large = -y, offset = -64, subtract = true;
    }
    const float phase = small / large * 32;
    const auto whole = static_cast<std::uint16_t>(phase);
    const auto& row = slopes()[whole];
    const float angle = row.angle + (phase - float(whole)) * row.step;
    return subtract ? offset - angle : offset + angle;
}

}  // namespace native::course::trig
