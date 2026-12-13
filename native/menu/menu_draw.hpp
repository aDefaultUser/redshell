#pragma once
#include <array>
#include <string>
#include <vector>

namespace native::menu {
using Color = std::array<int,4>;
inline constexpr Color white{255,255,255,255};
inline constexpr Color clear{0,0,0,0};
struct Vertex {
    float x{},y{},u{},v{}; // projected clip x,y, normalized UV
    Color tint=white;
    float layerOffset{};
};
enum class Wrap { clamp, repeat, mirror };
enum class Paint { texture, solid, glyph, icon, shine, movie };
struct Quad {
    std::string image; // button/timg/xxx.tpl or font/NAME.brfnt#0 or mii/0
    std::array<Vertex,4> vertices{}; // in original order, normally TL TR BR BL
    Paint paint=Paint::texture;
    Color low=clear, high=white;
    Color multiply=white; // glyph/icon opacity & tint, solid fill
    Wrap wrapU=Wrap::clamp, wrapV=Wrap::clamp;
    bool cutout{}; // Transparent texels leave the depth buffer untouched.
    float layer{}; // Larger values are closer to the viewer.
};
using DrawList=std::vector<Quad>;
struct PageFrame {
    unsigned tick{}; // 0 = first visible page submission, display 464, copy 447
    int focus{}; // 0..3 licenses, 4 options, 5 back
    int previous{-1};
    int sinceMove{-1}; // relative to first submission showing changed focus
    int sinceClick{-1}; // relative to first changed submission when clicking
    int sinceLeave{-1}; // relative to first animation update when exiting
    bool backward{};
    int previousScroll{-1};
    bool enteringBackward{};
    int subfocus{};
    int previousSubfocus{};
    std::array<int,6> sinceFocus{-1,-1,-1,-1,-1,-1};
    int movieStart{2};
};
}
