#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace native::race::layout {

using Bytes = std::span<const std::uint8_t>;
using Color = std::array<int, 4>;

struct Key {
    float frame, value, slope;
};

// Hermite keys interpolate in layout order. Step keys hold the last value reached.
struct Curve {
    std::vector<Key> keys;
    bool step{};
    float at(float frame) const;
};

struct Material {
    std::string name;
    std::array<Color, 3> registers{};  // TEV color registers 0 to 2, signed 10-bit
    std::array<Color, 4> konst{};
    std::string texture;  // First texture map, empty for untextured materials
    unsigned wrapS{}, wrapT{};
};

struct Pane {
    enum class Kind { null, picture, text };
    Kind kind{};
    std::string name;
    int parent{-1};
    std::vector<int> children;
    std::uint8_t flags{}, origin{}, alpha{};
    std::array<float, 3> translate{}, rotate{};
    std::array<float, 2> scale{1, 1}, size{};
    int material{-1};
    std::array<Color, 4> colors{};                 // Top left, top right, bottom left, bottom right
    std::array<std::array<float, 2>, 4> uv{};       // Same corner order
    // Text boxes
    std::uint8_t textOrigin{}, align{};
    std::array<float, 2> fontSize{};
    float charSpace{}, lineSpace{};
    Color top{}, bottom{};
    std::u16string text;

    bool visible() const { return flags & 1; }
    bool influencedAlpha() const { return flags & 2; }
};

struct Layout {
    std::vector<Pane> panes;  // Pane 0 is the root
    std::vector<Material> materials;
    std::vector<std::string> fonts;
    std::map<std::string, std::vector<std::string>, std::less<>> groups;

    int find(std::string_view name) const;
    Pane& pane(std::string_view name);
    const Pane& pane(std::string_view name) const;
};

Layout readLayout(Bytes data);

struct Animation {
    struct Target {
        std::string name;
        bool material{};
        std::uint32_t type{};  // RLPA, RLVC, RLMC, RLTP, RLVI or RLTS
        unsigned index{}, channel{};
        Curve curve;
    };
    float frames{};
    bool loop{};
    std::vector<std::string> textures;
    std::vector<Target> targets;
};

Animation readAnimation(Bytes data);

// Set animated values at the frame. Targets outside the layout are ignored.
void apply(const Animation& animation, float frame, Layout& layout);

// Control placement from a .brctr variant, in widescreen layout units.
struct Placement {
    std::string layout;
    std::array<float, 3> position{};
    std::array<float, 2> scale{1, 1};
    float delay{};  // Ticks a menu control waits before it slides in
    struct Group {
        std::string name, panes;
        std::vector<std::pair<std::string, std::string>> animations;  // Name and file
    };
    std::vector<Group> groups;
    const Group& group(std::string_view name) const;
};

Placement readControl(Bytes data, std::string_view variant);

// Single-precision sine and cosine of a layout angle in degrees, from the
// 256-step table that the layout library interpolates.
std::array<float, 2> sinCos(float degrees);

}  // namespace native::race::layout
