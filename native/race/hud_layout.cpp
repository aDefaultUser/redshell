#include "hud_layout.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace native::race::layout {
namespace {

constexpr std::uint32_t tag(const char (&name)[5]) {
    return std::uint32_t(name[0]) << 24 | std::uint32_t(name[1]) << 16 | std::uint32_t(name[2]) << 8 |
           std::uint32_t(name[3]);
}

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Reader {
    Bytes bytes;
    Reader at(std::size_t offset, std::size_t count = std::dynamic_extent) const {
        require(offset <= bytes.size() && (count == std::dynamic_extent || count <= bytes.size() - offset),
                "Truncated layout resource");
        return {bytes.subspan(offset, count)};
    }
    unsigned u8(std::size_t i) const { return at(i, 1).bytes[0]; }
    unsigned u16(std::size_t i) const { return u8(i) << 8 | u8(i + 1); }
    std::uint32_t u32(std::size_t i) const { return std::uint32_t(u16(i)) << 16 | u16(i + 2); }
    int s16(std::size_t i) const { return std::int16_t(std::uint16_t(u16(i))); }
    float f32(std::size_t i) const {
        const float value = std::bit_cast<float>(u32(i));
        require(std::isfinite(value), "Invalid layout number");
        return value;
    }
    std::string text(std::size_t i, std::size_t limit = std::dynamic_extent) const {
        const auto view = at(i, limit == std::dynamic_extent ? std::dynamic_extent : limit).bytes;
        const auto end = std::find(view.begin(), view.end(), 0);
        require(limit != std::dynamic_extent || end != view.end(), "Unterminated layout name");
        return {view.begin(), end};
    }
    Color rgba(std::size_t i) const { return {int(u8(i)), int(u8(i + 1)), int(u8(i + 2)), int(u8(i + 3))}; }

    template <class Visit>
    void sections(std::uint32_t magic, Visit visit) const {
        require(u32(0) == magic && u16(4) == 0xfeff && u32(8) <= bytes.size(), "Unexpected layout resource");
        std::size_t pos = u16(12);
        for (unsigned n = u16(14); n--;) {
            const auto length = u32(pos + 4);
            require(length >= 8, "Invalid layout section");
            visit(u32(pos), at(pos, length));
            pos += length;
        }
    }
};

std::vector<std::string> nameTable(Reader section) {
    std::vector<std::string> names(section.u16(8));
    for (unsigned i = 0; i < names.size(); ++i) names[i] = section.text(12 + section.u32(12 + 8 * i));
    return names;
}

Material readMaterial(Reader m, const std::vector<std::string>& textures) {
    Material result;
    result.name = m.text(0, 20);
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned k = 0; k < 4; ++k) result.registers[i][k] = m.s16(20 + 8 * i + 2 * k);
    for (unsigned i = 0; i < 4; ++i) result.konst[i] = m.rgba(44 + 4 * i);
    if (m.u32(60) & 15) {
        const auto index = m.u16(64);
        require(index < textures.size(), "Material texture outside layout");
        result.texture = textures[index];
        result.wrapS = m.u8(66);
        result.wrapT = m.u8(67);
    }
    return result;
}

Pane readPane(Reader s, std::uint32_t type) {
    Pane pane;
    pane.kind = type == tag("pic1") ? Pane::Kind::picture : type == tag("txt1") ? Pane::Kind::text : Pane::Kind::null;
    pane.flags = s.u8(8);
    pane.origin = s.u8(9);
    pane.alpha = s.u8(10);
    pane.name = s.text(12, 16);
    for (unsigned i = 0; i < 3; ++i) {
        pane.translate[i] = s.f32(36 + 4 * i);
        pane.rotate[i] = s.f32(48 + 4 * i);
    }
    pane.scale = {s.f32(60), s.f32(64)};
    pane.size = {s.f32(68), s.f32(72)};
    if (pane.kind == Pane::Kind::picture) {
        for (unsigned i = 0; i < 4; ++i) {
            pane.colors[i] = s.rgba(76 + 4 * i);
            if (s.u8(94)) pane.uv[i] = {s.f32(96 + 8 * i), s.f32(100 + 8 * i)};
        }
        pane.material = int(s.u16(92));
    } else if (pane.kind == Pane::Kind::text) {
        pane.material = int(s.u16(80));
        pane.textOrigin = s.u8(84);
        pane.align = s.u8(85);
        pane.top = s.rgba(92);
        pane.bottom = s.rgba(96);
        pane.fontSize = {s.f32(100), s.f32(104)};
        pane.charSpace = s.f32(108);
        pane.lineSpace = s.f32(112);
        const auto length = s.u16(78), offset = s.u32(88);
        for (unsigned i = 0; i + 1 < length; i += 2) {
            const auto c = char16_t(s.u16(offset + i));
            if (!c) break;
            pane.text.push_back(c);
        }
    }
    return pane;
}

}  // namespace

float Curve::at(float frame) const {
    require(!keys.empty(), "Empty layout curve");
    if (step) {
        float value = keys.front().value;
        for (const auto& key : keys)
            if (frame >= key.frame) value = key.value;
        return value;
    }
    if (frame <= keys.front().frame) return keys.front().value;
    for (std::size_t i = 1; i < keys.size(); ++i) {
        if (frame >= keys[i].frame) continue;
        const Key& start = keys[i - 1];
        const Key& end = keys[i];
        if (frame - end.frame > -0.001f) return end.value;
        // Hermite interpolation in the layout library's single-precision order.
        const float t = frame - start.frame;
        const float inverse = 1.f / (end.frame - start.frame);
        const float quadratic = inverse * (t * t);
        const float normalizedSquare = quadratic * inverse;
        const float cubic = t * normalizedSquare;
        const float normalizedCube = cubic * inverse;
        const float left = 1.f + (2.f * normalizedCube - 3.f * normalizedSquare);
        const float right = -2.f * normalizedCube + 3.f * normalizedSquare;
        const float values = start.value * left + end.value * right;
        const float outgoing = start.slope * (t + (cubic - 2.f * quadratic));
        const float incoming = end.slope * (cubic - quadratic);
        return incoming + (outgoing + values);
    }
    return keys.back().value;
}

int Layout::find(std::string_view name) const {
    for (unsigned i = 0; i < panes.size(); ++i)
        if (panes[i].name == name) return int(i);
    return -1;
}

Pane& Layout::pane(std::string_view name) {
    const int index = find(name);
    if (index < 0) throw std::out_of_range("Missing layout pane " + std::string(name));
    return panes[index];
}

const Pane& Layout::pane(std::string_view name) const { return const_cast<Layout*>(this)->pane(name); }

Layout readLayout(Bytes data) {
    Layout layout;
    std::vector<std::string> textures;
    std::vector<int> parents{-1};
    int last = -1;
    std::vector<std::string> groupStack;
    Reader{data}.sections(tag("RLYT"), [&](std::uint32_t type, Reader s) {
        if (type == tag("txl1")) textures = nameTable(s);
        if (type == tag("fnl1")) layout.fonts = nameTable(s);
        if (type == tag("mat1"))
            for (unsigned i = 0, n = s.u16(8); i < n; ++i)
                layout.materials.push_back(readMaterial(s.at(s.u32(12 + 4 * i)), textures));
        if (type == tag("pan1") || type == tag("pic1") || type == tag("txt1") || type == tag("wnd1") ||
            type == tag("bnd1")) {
            auto pane = readPane(s, type);
            require(pane.material < int(layout.materials.size()), "Pane material outside layout");
            pane.parent = parents.back();
            last = int(layout.panes.size());
            if (pane.parent >= 0) layout.panes[pane.parent].children.push_back(last);
            layout.panes.push_back(std::move(pane));
        }
        if (type == tag("pas1")) {
            require(last >= 0, "Layout child list without a parent");
            parents.push_back(last);
        }
        if (type == tag("pae1")) {
            require(parents.size() > 1, "Unbalanced layout pane list");
            parents.pop_back();
        }
        if (type == tag("grp1")) {
            auto& members = layout.groups[s.text(8, 16)];
            for (unsigned i = 0, n = s.u16(24); i < n; ++i) members.push_back(s.text(28 + 16 * i, 16));
        }
    });
    require(!layout.panes.empty(), "Layout without panes");
    return layout;
}

Animation readAnimation(Bytes data) {
    Animation animation;
    Reader{data}.sections(tag("RLAN"), [&](std::uint32_t type, Reader s) {
        if (type != tag("pai1")) return;
        animation.frames = float(s.u16(8));
        animation.loop = s.u8(10) != 0;
        for (unsigned i = 0, n = s.u16(12); i < n; ++i) animation.textures.push_back(s.text(20 + s.u32(20 + 4 * i)));
        const auto table = s.u32(16);
        for (unsigned i = 0, n = s.u16(14); i < n; ++i) {
            const auto content = s.at(s.u32(table + 4 * i));
            const auto name = content.text(0, 20);
            const bool material = content.u8(21) == 1;
            for (unsigned j = 0, kinds = content.u8(20); j < kinds; ++j) {
                const auto info = content.at(content.u32(24 + 4 * j));
                for (unsigned k = 0, count = info.u8(4); k < count; ++k) {
                    const auto record = info.at(info.u32(8 + 4 * k));
                    Animation::Target target{name, material, info.u32(0), record.u8(0), record.u8(1), {}};
                    const unsigned curve = record.u8(2);
                    require(curve == 1 || curve == 2, "Unknown layout curve type");
                    target.curve.step = curve == 1;
                    const auto keys = record.at(record.u32(8));
                    for (unsigned n = 0, total = record.u16(4); n < total; ++n) {
                        if (curve == 2)
                            target.curve.keys.push_back(
                                {keys.f32(12 * n), keys.f32(12 * n + 4), keys.f32(12 * n + 8)});
                        else
                            target.curve.keys.push_back({keys.f32(8 * n), float(keys.u16(8 * n + 4)), 0});
                    }
                    require(!target.curve.keys.empty(), "Layout curve without keys");
                    animation.targets.push_back(std::move(target));
                }
            }
        }
    });
    return animation;
}

void apply(const Animation& animation, float frame, Layout& layout) {
    auto color = [](float value) { return int(std::clamp(value + 0.5f, 0.f, 255.f)); };
    for (const auto& target : animation.targets) {
        const float value = target.curve.at(frame);
        if (target.material) {
            auto found = std::find_if(layout.materials.begin(), layout.materials.end(),
                                      [&](const Material& m) { return m.name == target.name; });
            if (found == layout.materials.end()) continue;
            if (target.type == tag("RLMC")) {
                const unsigned c = target.channel;
                if (c >= 4 && c < 16) found->registers[c / 4 - 1][c % 4] = color(value);
                else if (c >= 16 && c < 32)
                    found->konst[(c - 16) / 4][c % 4] = color(value);
            } else if (target.type == tag("RLTP")) {
                const auto index = unsigned(value);
                require(index < animation.textures.size(), "Texture pattern outside animation");
                found->texture = animation.textures[index];
            }
            continue;
        }
        const int index = layout.find(target.name);
        if (index < 0) continue;
        auto& pane = layout.panes[index];
        if (target.type == tag("RLPA")) {
            const unsigned c = target.channel;
            if (c < 3) pane.translate[c] = value;
            else if (c < 6) pane.rotate[c - 3] = value;
            else if (c < 8) pane.scale[c - 6] = value;
            else if (c < 10) pane.size[c - 8] = value;
        } else if (target.type == tag("RLVC")) {
            if (target.channel < 16) pane.colors[target.channel / 4][target.channel % 4] = color(value);
            else if (target.channel == 16) pane.alpha = std::uint8_t(color(value));
        } else if (target.type == tag("RLVI")) {
            pane.flags = std::uint8_t(value != 0 ? pane.flags | 1 : pane.flags & ~1);
        }
    }
}

const Placement::Group& Placement::group(std::string_view name) const {
    for (const auto& g : groups)
        if (g.name == name) return g;
    throw std::out_of_range("Missing control animation group " + std::string(name));
}

Placement readControl(Bytes data, std::string_view variant) {
    const Reader c{data};
    require(c.u32(0) == tag("bctr") && c.u32(4) == 0x00020001, "Expected layout control");
    const auto strings = c.u16(16);
    auto text = [&](unsigned offset) { return c.text(strings + offset); };
    Placement placement;
    placement.layout = text(1);
    const auto block = c.u16(12);
    const auto groups = block + c.u16(block), animations = block + c.u16(block + 4);
    for (unsigned i = 0, n = c.u16(block + 2); i < n; ++i) {
        const auto g = groups + 8 * i;
        Placement::Group group{text(c.u16(g)), text(c.u16(g + 2)), {}};
        for (unsigned k = c.u16(g + 4), end = k + c.u16(g + 6); k < end; ++k)
            group.animations.emplace_back(text(c.u16(animations + 12 * k)), text(c.u16(animations + 12 * k + 2)));
        placement.groups.push_back(std::move(group));
    }
    const auto variants = c.u16(14);
    const auto first = variants + c.u16(variants);
    for (unsigned i = 0, n = c.u16(variants + 2); i < n; ++i) {
        const auto v = first + 60 * i;
        if (text(c.u16(v)) != variant) continue;
        placement.position = {c.f32(v + 32), c.f32(v + 36), c.f32(v + 40)};
        placement.scale = {c.f32(v + 44), c.f32(v + 48)};
        placement.delay = c.f32(v + 8);
        return placement;
    }
    throw std::out_of_range("Missing control variant " + std::string(variant));
}

std::array<float, 2> sinCos(float degrees) {
    // The table holds 256 steps per turn with a linear correction per step.
    const float index = degrees * (256.f / 360.f);
    float magnitude = std::fabs(index);
    while (magnitude >= 65536.f) magnitude -= 65536.f;
    const unsigned whole = unsigned(magnitude);
    const float fraction = magnitude - float(whole);
    const double step = 2 * std::numbers::pi / 256;
    const unsigned i = whole & 255;
    const float sine = float(std::sin(step * i)), nextSine = float(std::sin(step * (i + 1)));
    const float cosine = float(std::cos(step * i)), nextCosine = float(std::cos(step * (i + 1)));
    const float s = sine + fraction * (nextSine - sine);
    const float c = cosine + fraction * (nextCosine - cosine);
    return {index < 0 ? -s : s, c};
}

}  // namespace native::race::layout
