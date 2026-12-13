#include "kart_menu.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "logic/navigation.hpp"
#include "prompt/animation/prompt_animation.hpp"

namespace native::menu {
namespace {
using Hover = port::license::Hover;
using prompt::detail::Key;
using prompt::detail::opacity;
using prompt::detail::sample;

void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Invalid vehicle menu resource line " + std::to_string(where.line()));
}

struct Block {
    std::span<const std::uint8_t> bytes;
    Block at(std::size_t offset, std::size_t count = std::dynamic_extent) const {
        check(offset <= bytes.size() && (count == std::dynamic_extent || count <= bytes.size() - offset));
        return {bytes.subspan(offset, count)};
    }
    unsigned byte(std::size_t i) const { return at(i, 1).bytes[0]; }
    unsigned half(std::size_t i) const { return (byte(i) << 8) | byte(i + 1); }
    unsigned word(std::size_t i) const { return (half(i) << 16) | half(i + 2); }
    float number(std::size_t i) const {
        float n = std::bit_cast<float>(word(i));
        check(std::isfinite(n) && std::abs(n) < 16384);
        return n;
    }
    std::string_view name(bool fixedWidth = false) const {
        auto end = std::find(bytes.begin(), bytes.end(), 0);
        check(fixedWidth || end != bytes.end());
        return {reinterpret_cast<const char*>(bytes.data()), std::size_t(end - bytes.begin())};
    }
    Color color(std::size_t i) const {
        Color c;
        for (auto& v : c) {
            v = std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(half(i)));
            i += 2;
        }
        return c;
    }
    template <class Visitor>
    void sections(unsigned signature, Visitor visit) const {
        check(word(0) == signature && half(4) == 0xfeff && word(8) == bytes.size());
        std::size_t pos = half(12);
        for (unsigned n = 0; n < half(14); ++n) {
            const auto length = word(pos + 4);
            check(length >= 8);
            visit(at(pos, length));
            pos += length;
        }
    }
};

struct Curve {
    std::vector<Key> keys;
    float at(float frame) const {
        check(!keys.empty());
        for (std::size_t i = 1; i < keys.size(); ++i)
            if (frame < keys[i].frame) return sample(frame, keys[i - 1], keys[i]);
        return keys.back().value;
    }
};

struct Light {
    Curve x, y, alpha;
};

struct Animation {
    Curve scale, shade, dim, dimX, dimY, base, shift;
    std::array<Curve, 6> text;
    Light flash, icon, pulse;
    Animation(Block file, std::string_view light = {}) {
        file.sections(0x524c414e, [&](Block part) {
            if (part.word(0) != 0x70616931) return;
            for (unsigned i = 0; i < part.half(14); ++i) {
                auto target = part.at(part.word(std::size_t(part.word(16)) + 4 * i));
                const auto name = target.at(0, 20).name(true);
                for (unsigned j = 0; j < target.byte(20); ++j) {
                    auto track = target.at(target.word(24 + 4 * j));
                    for (unsigned k = 0; k < track.byte(4); ++k) {
                        auto record = track.at(track.word(8 + 4 * k));
                        const unsigned channel = record.byte(1);
                        Curve* dest = nullptr;
                        const auto type = track.word(0);
                        if (type == 0x524c5041 && channel == 6 && name == "pause_w_null") dest = &scale;
                        if (type == 0x524c5643 && channel == 16 && name == "color_down") dest = &shade;
                        if (type == 0x524c4d43 && channel == 8 && name == "black_base") dest = &base;
                        if (name == "chara_c_down") {
                            if (type == 0x524c5643 && channel == 16) dest = &dim;
                            if (type == 0x524c5041 && channel == 6) dest = &dimX;
                            if (type == 0x524c5041 && channel == 7) dest = &dimY;
                        }
                        if (type == 0x524c5453 && channel == 0 && name == "fuchi_pattern") dest = &shift;
                        if (type == 0x524c4d43 && name == "text" && channel >= 4 && channel < 11 && channel != 7)
                            dest = &text[channel - (channel < 7 ? 4 : 5)];
                        Light* fx = nullptr;
                        if (name == light) fx = &flash;
                        if (name == "fuchi_pattern_01") fx = &pulse;
                        if ((light == "text_light_01" && name == "icon_light_01") ||
                            (light == "text_light_02" && name == "icon_light_02"))
                            fx = &icon;
                        if (fx) {
                            if (type == 0x524c5041 && channel == 6) dest = &fx->x;
                            if (type == 0x524c5041 && channel == 7) dest = &fx->y;
                            if (type == 0x524c5643 && channel == 16) dest = &fx->alpha;
                        }
                        if (!dest) continue;
                        check(record.byte(2) == 2 && record.half(4) > 0 && record.half(4) < 128 && dest->keys.empty());
                        const auto keys = record.at(record.word(8));
                        for (unsigned n = 0; n < record.half(4); ++n)
                            dest->keys.push_back(
                                {keys.number(12 * n), keys.number(12 * n + 4), keys.number(12 * n + 8)});
                    }
                }
            }
        });
    }
};

Block variant(Block control, unsigned index) {
    check(control.word(0) == 0x62637472 && control.word(4) == 0x00020001);
    auto variants = control.at(control.half(14));
    check(index < variants.half(2));
    return variants.at(variants.half(0) + 60 * index, 60);
}

constexpr float root = 1.000000119f, wide = 608.f / 832;
struct Tracks {
    Animation idle, select, selected, release, scroll, press, hover;

    static Block read(const MenuResources& files, const std::string& base, const std::string& name) {
        return {files.at("button/anim/" + base + "_" + name + ".brlan")};
    }

    Tracks(const MenuResources& files, const std::string& base, const std::string& light)
        : idle(read(files, base, "free")),
          select(read(files, base, "free_to_select")),
          selected(read(files, base, "select")),
          release(read(files, base, "select_to_free")),
          scroll(read(files, base, "fuchi_check_loop")),
          press(read(files, base, light + "_light_01_ok"), light + "_light_01"),
          hover(read(files, base, light + "_light_02_select"), light + "_light_02") {}

    const Animation& get(Hover::State state) const {
        switch (state) {
            case Hover::State::free:
                return idle;
            case Hover::State::selecting:
                return select;
            case Hover::State::selected:
                return selected;
            case Hover::State::releasing:
                return release;
        }
        return idle;
    }
};

struct Part {
    enum Kind {
        fixed,
        base,
        movie,
        rim,
        shade,
        dim,
        label,
        press,
        hover,
        pulse,
        iconPress,
        iconHover,
        locked
    } kind = fixed;
    Quad quad;
    float x{}, y{}, sx{1}, sy{1};
    bool badge{};
};
struct Control {
    float x{}, y{}, sx{}, sy{};
    int delay{};
    explicit Control(Block position)
        : x(position.number(32)),
          y(position.number(36)),
          sx(position.number(44)),
          sy(position.number(48)),
          delay(int(position.number(8))) {}
    Control() = default;
};
using Parts = std::vector<Part>;

void caption(Parts& parts, const Part& layer, const Font& font, std::u16string_view label, Block pane) {
    const auto fixed = [](float n) { return std::trunc(n * 64.f) / 64.f; };
    const float sx = pane.number(100) / font.width;
    const float spacing = pane.number(108);
    const float y = fixed(pane.number(104) * .5f);
    const bool right = pane.byte(9) == 5;
    float width = -spacing;
    for (auto c : label)
        width = right ? std::fma(float(font.lookup(c).advance), sx, width + spacing) : width + font.lookup(c).advance;
    // Centered captions accumulate advances in font units. Help is aligned
    // to the right edge after applying its negative letter spacing.
    const float center = right ? 0.f : -.5f * (width * sx);
    float cursor = right ? -width : 0.f;
    for (auto c : label) {
        const auto& g = font.lookup(c);
        const auto& atlas = font.sheets.at(g.sheet);
        auto& q = parts.emplace_back(layer).quad;
        q.image = "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet);
        q.paint = Paint::glyph;
        const float u = float(g.x - 1) / atlas.width, v = float(g.y - 1) / atlas.height;
        const float u1 = u + float(g.width) / atlas.width, v1 = v + float(font.cellHeight) / atlas.height;
        const float left = std::fma(float(g.left), sx, cursor);
        const float l = fixed(center + left);
        const float r =
            fixed(center + (right ? cursor + (g.left + g.width) * sx : std::fma(float(g.left + g.width), sx, cursor)));
        q.vertices = {{{l, y, u, v}, {r, y, u1, v}, {r, -y, u1, v1}, {l, -y, u, v1}}};
        cursor = std::fma(float(g.advance), sx, cursor + spacing);
    }
}

Parts loadParts(const MenuResources& files, const std::string& layout, const Font& font, bool retro,
                std::u16string_view text = {}) {
    const Block model{files.at("button/blyt/" + layout + ".brlyt")};
    Block textures, materials;
    float layer = 0;
    Parts parts;
    model.sections(0x524c5954, [&](Block section) {
        const auto type = section.word(0);
        if (type == 0x74786c31) textures = section;
        if (type == 0x6d617431) materials = section;
        if (type == 0x70616e31) layer += section.number(44);
        const bool pic = type == 0x70696331;
        if ((!pic && type != 0x74787431) || !(section.byte(8) & 1)) return;
        const auto name = section.at(12, 16).name(true);
        const auto id = section.half(pic ? 92 : 80);
        check(id < materials.half(8));
        const auto material = materials.at(materials.word(12 + 4 * id));
        Part part;
        part.x = section.number(36);
        part.y = section.number(40);
        part.sx = section.number(60);
        part.sy = section.number(64);
        auto& q = part.quad;
        q.layer = (layer + section.number(44)) / 20;
        q.low = material.color(20);
        q.high = material.color(28);
        if (!pic) {
            if (name == "text") part.kind = Part::label;
            if (name == "text_light_01") part.kind = Part::press;
            if (name == "text_light_02") part.kind = Part::hover;
            q.multiply[3] = section.byte(10);
            caption(parts, part, font, text, section);
            return;
        }
        const auto texture = material.half(64);
        check(texture < textures.half(8) && section.byte(94) == 1);
        q.image = "button/timg/";
        q.image += textures.at(12).at(textures.word(12 + 8 * texture)).name();
        check(material.byte(66) <= 2 && material.byte(67) <= 2);
        q.wrapU = static_cast<Wrap>(material.byte(66));
        q.wrapV = static_cast<Wrap>(material.byte(67));
        part.badge = name.starts_with("chara");
        if (name == "fuchi_pattern") {
            part.kind = Part::rim;
            q.low = retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255};
            q.high = retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255};
        } else if (name == "color_down")
            part.kind = Part::shade;
        else if (name == "color_base")
            part.kind = Part::base;
        else if (name == "black_base")
            part.kind = Part::movie;
        else if (name == "chara_c_down")
            part.kind = Part::dim;
        else if (name == "hatena")
            part.kind = Part::locked;
        else if (name == "chara_light_01") {
            part.kind = Part::press;
            // The stop animation resets the six-row layout's enlarged light.
            part.sx = part.sy = 1;
        } else if (name == "chara_light_02")
            part.kind = Part::hover;
        else if (name == "icon_light_01")
            part.kind = Part::iconPress;
        else if (name == "icon_light_02")
            part.kind = Part::iconHover;
        else if (name == "fuchi_pattern_01") {
            part.kind = Part::pulse;
            q.paint = Paint::shine;
        }
        const auto w = section.number(68), h = section.number(72);
        const auto pivot = section.byte(9);
        const auto left = -.5f * (pivot % 3) * w, top = .5f * (pivot / 3) * h;
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned corner = i < 2 ? i : 5 - i;
            auto& v = q.vertices[i];
            v.x = left + (corner % 2 ? w : 0);
            v.y = top - (corner / 2 ? h : 0);
            v.u = section.number(96 + corner * 8);
            v.v = section.number(100 + corner * 8);
            for (int k = 0; k < 4; ++k) v.tint[k] = section.byte(76 + corner * 4 + k);
            v.tint[3] = v.tint[3] * int(section.byte(10)) / 255;
        }
        parts.push_back(std::move(part));
    });
    check(!parts.empty());
    return parts;
}

float slide(const PageFrame& frame, int delay, int last) {
    auto progress = [](int n) { return std::clamp(n, 0, 10) * .1f; };
    if (frame.sinceLeave >= 0)
        return frame.backward ? 608 * progress(frame.sinceLeave + 1 - last + delay)
                              : -608 * progress(frame.sinceLeave + 1 - delay);
    const int hold = 1 + (frame.enteringBackward ? last - delay : delay);
    return (frame.enteringBackward ? -608 : 608) * (1 - progress(int(std::min(frame.tick, 24u)) - hold));
}

struct Entry {
    Hover hover;
    unsigned scroll = 30, flash = 0;
};

struct State {
    std::array<Entry, 12> entries{};
    std::array<int, 12> order{};
    unsigned tick = ~0u;
    int layoutSize{}, layoutGroup{};

    void advance(const PageFrame& f, int count, int group, bool drift) {
        const bool changed = layoutSize != count || layoutGroup != group;
        if (!changed && tick == f.tick) return;
        if (changed || !f.tick || f.tick != tick + 1) {
            entries = {};
            // Re-entering the same grid preserves its per-row draw order.
            if (changed) {
                for (int i = 0; i < count; ++i) order[i] = i;
                if (drift && count == 3) {
                    order[0] = 2;
                    order[1] = 0;
                    order[2] = 1;
                }
                layoutSize = count;
                layoutGroup = group;
            }
            if (f.focus >= 0 && f.focus < count) {
                auto& b = entries[f.focus];
                b.hover = {Hover::State::selected, float((f.tick + 1) % 92)};
                b.scroll = f.tick % 199;
            }
        } else {
            for (int i = 0; i < count; ++i) {
                auto& b = entries[i];
                const auto old = b.hover.state;
                const bool focus = f.focus == i;
                b.hover.advance(focus, drift && i == 2 ? 5.f : 6.f, 100, 92);
                if (b.hover.state == Hover::State::free)
                    b.scroll = 30;
                else if (old != Hover::State::free)
                    b.scroll = (b.scroll + 1) % 199;
                if (focus && (old == Hover::State::free || old == Hover::State::releasing || f.sinceClick == 0))
                    b.flash = 1;
                else if (b.flash && b.flash < 30)
                    ++b.flash;
            }
        }
        // Each vehicle row orders its own children. A departing highlight
        // stays raised until the release finishes, even if focus has moved.
        auto raised = [&](int index) { return entries[index].hover.state != Hover::State::free; };
        for (int begin = 0; begin < count; begin += group) {
            const auto end = order.begin() + begin + group;
            for (auto it = order.begin() + begin; it != end; ++it) {
                const auto lowest = std::min_element(it, end, [&](int a, int b) { return raised(a) < raised(b); });
                std::iter_swap(it, lowest);
            }
        }
        tick = f.tick;
    }
};

void project(Quad& q, float tx, float ty, float sx, float sy) {
    for (auto& v : q.vertices) {
        const float x = v.x * sx + tx, y = v.y * sy + ty;
        v.x = (x * (1.f / 304) * 304 + 304) * (2.f / 640) - 1;
        v.y = (y * (1.f / 228) * -228 + 228) * (2.f / 528) - 1;
    }
}

void movie(Quad& q, const PageFrame& frame, int strip, int level, bool dim) {
    const int time = int(std::min(frame.tick, 100u)) - frame.movieStart;
    // Strips fade independently. At time -2 the decoder still has the last
    // page's picture bound. The adjacent submissions use the layout pattern.
    const int alpha = std::clamp((time + 1 - 7 * strip) * 7, 1, 255);
    q.high = {level, level, level, 255};
    for (auto& v : q.vertices) v.tint[3] = alpha;
    if (time < 0 && time != -2) {
        if (dim) {
            constexpr float sine = .05233427f, cosine = .9985943f;
            for (auto& v : q.vertices) {
                const float u = v.u, w = v.v;
                v.u = (u * cosine - w * sine) + (.5f - .5f * cosine + .5f * sine);
                v.v = (u * sine + w * cosine) + (.5f - .5f * sine - .5f * cosine);
            }
        }
        return;
    }
    q.image = "movie/drift";
    q.paint = Paint::movie;
    q.wrapU = q.wrapV = Wrap::clamp;
    if (dim) q.multiply = {127, 127, 127, 255};
    for (int i = 0; i < 4; ++i) {
        auto& v = q.vertices[i];
        v.u = i == 1 || i == 2 ? 1.f : 0.f;
        v.v = (strip + (i >= 2)) * .5f;
    }
}

enum class Group { vehicle, drift, help };
void draw(DrawList& dst, const Parts& parts, const Tracks& tracks, const PageFrame& f, const Entry& entry,
          const Control& pos, int last, int index, bool retro, Group group, int vehicle = -1, bool mirror = false) {
    const auto& anim = tracks.get(entry.hover.state);
    const auto time = entry.hover.frame;
    const auto scale = anim.scale.at(time);
    const auto parentX = (pos.x + slide(f, pos.delay, last)) * root;
    const auto parentY = pos.y * root - (group == Group::help ? 20 * pos.sy * root : 0.f);
    const float sizeX = pos.sx * root * (group == Group::drift ? wide : 1.f) * scale;
    const float sizeY = pos.sy * root * scale;
    const auto click = f.focus == index && !f.backward ? f.sinceClick + 1 : 0;
    const bool help = group == Group::help;
    const float shift = help ? 0.f : (.5f + tracks.scroll.shift.at(entry.scroll)) - .5f;
    for (const auto& part : parts) {
        if ((part.badge && vehicle < 0) || (part.kind == Part::locked && vehicle >= 0)) continue;
        auto& q = dst.emplace_back(part.quad);
        if (part.badge) q.image = "vehicle/" + std::to_string(vehicle);
        const bool glyph = q.paint == Paint::glyph;
        const float factor = help && glyph ? 1.2f : 1;
        const float sx = sizeX * factor;
        const float sy = sizeY * factor;
        float xScale = part.sx, yScale = part.sy;
        auto light = [&](const Light& effect, float frame) {
            xScale = effect.x.at(frame);
            yScale = effect.y.at(frame);
            const auto alpha = opacity(effect.alpha.at(frame));
            if (glyph)
                q.multiply[3] = alpha;
            else
                for (auto& v : q.vertices) v.tint[3] = alpha;
        };
        switch (part.kind) {
            case Part::base:
                q.low = q.high = !retro && f.focus == index ? Color{210, 170, 0, 70} : Color{0, 0, 0, 70};
                break;
            case Part::movie:
                movie(q, f, index, opacity(anim.base.at(time)), entry.hover.state == Hover::State::free);
                if (mirror) xScale = -xScale;
                break;
            case Part::rim:
                for (auto& v : q.vertices) v.u += shift;
                break;
            case Part::dim:
            case Part::shade: {
                if (part.kind == Part::dim && !anim.dimX.keys.empty()) {
                    xScale = anim.dimX.at(time);
                    yScale = anim.dimY.at(time);
                }
                const int alpha = opacity((part.kind == Part::dim ? anim.dim : anim.shade).at(time));
                for (auto& v : q.vertices) v.tint[3] = alpha;
                break;
            }
            case Part::label:
                for (int i = 0; i < 3; ++i) {
                    q.low[i] = opacity(anim.text[i].at(time));
                    q.high[i] = opacity(anim.text[i + 3].at(time));
                }
                break;
            case Part::press:
            case Part::iconPress:
                if (click > 0) light(part.kind == Part::press ? tracks.press.flash : tracks.press.icon, click);
                break;
            case Part::hover:
            case Part::iconHover:
                if (entry.flash) light(part.kind == Part::hover ? tracks.hover.flash : tracks.hover.icon, entry.flash);
                break;
            case Part::pulse:
                light(anim.pulse, time);
                break;
            case Part::locked:
            case Part::fixed:
                break;
        }
        project(q, part.x * sx + parentX, part.y * sy + parentY, sx * (help ? wide * xScale : xScale), sy * yScale);
    }
}

std::string layoutName(Block control) { return std::string(control.at(control.half(16)).at(1).name()); }
struct Grid {
    Parts parts;
    std::array<Control, 12> cells;
    std::unique_ptr<const Tracks> tracks;
    int last{};
};

unsigned gridIndex(unsigned count, unsigned columns) {
    if (!columns) columns = count > 6 ? 2 : 1;
    check(columns <= 2 && count >= 3 * columns && count <= 6 * columns && count % columns == 0);
    return (columns - 1) * 4 + count / columns - 3;
}
}  // namespace

struct KartMenu::Data {
    bool retro;
    std::array<Grid, 8> grids;
    std::array<Control, 3> pos{};
    std::array<Parts, 2> drift, transmission;
    Parts help;
    Tracks options, icon;
    State vehicleState, driftState;

    Data(bool mod, const Font& font, const MenuResources& files)
        : retro(mod), options(files, "common_w110_drift_menu", "text"), icon(files, "open_icon_rule", "text") {
        const Block choice{files.at("button/ctrl/PadEasy.brctr")};
        const Block hint{files.at("button/ctrl/DriftHelp.brctr")};
        for (int i = 0; i < 2; ++i) {
            // The control file lists top first. Navigation and video strips use bottom first.
            pos[i] = Control(variant(choice, 1 - i));
            drift[i] = loadParts(files, layoutName(choice), font, mod, files.message(0xceb - i));
            if (mod)
                transmission[i] =
                    loadParts(files, layoutName(choice), font, mod, files.message(0x2838 - i, "message/Common.bmg"));
        }
        pos[2] = Control(variant(hint, 0));
        help = loadParts(files, layoutName(hint), font, mod, files.message(0xcec));
        for (int rows = 3; rows <= 6; ++rows) {
            const std::string suffix = std::to_string(rows) + ".brctr";
            const Block parents{files.at("control/ctrl/MachineSelectNULL" + suffix)};
            const Control group(variant(parents, 0));
            for (int columns = 1; columns <= 2; ++columns) {
                const Block buttons{files.at("button/ctrl/MachineSelect" + std::to_string(columns) + "_" + suffix)};
                auto& grid = grids[gridIndex(rows * columns, columns)];
                const auto layout = layoutName(buttons);
                grid.parts = loadParts(files, layout, font, mod);
                // Ten vehicles share the twelve-vehicle animation set.
                const std::string animations = rows == 5 && columns == 2 ? "common_w030_machine_12" : layout;
                grid.tracks = std::make_unique<Tracks>(files, animations, "chara");
                for (int r = 0; r < rows; ++r) {
                    const Control row(variant(parents, r + 1));
                    for (int c = 0; c < columns; ++c) {
                        auto& cell = grid.cells[r * columns + c];
                        cell = Control(variant(buttons, c));
                        cell.x += row.x + group.x;
                        cell.y += row.y + group.y;
                        cell.delay = row.delay;
                    }
                    grid.last = row.delay;
                }
            }
        }
    }
};

KartMenu::KartMenu(bool retro, const Font& font, const MenuResources& files)
    : data(std::make_shared<Data>(retro, font, files)) {}

int KartMenu::badgeHeight(unsigned count, unsigned columns) {
    constexpr int heights[]{96, 72, 60, 44};
    return heights[gridIndex(count, columns) % 4];
}

void KartMenu::preview(DrawList& dst, const PageFrame& f, bool drift, unsigned rows) const {
    if (!rows) rows = data->retro ? 6 : 3;
    check(rows >= 3 && rows <= 6);
    const auto last = data->grids[rows - 3].last;
    float x = -160, y = 60, offset = 0;
    if (!drift) {
        x = -120;
        y = 50;
        // PAL carries the preview into drift. The mod moves it with the grid.
        if (!data->retro && f.sinceLeave >= 0 && !f.backward) {
            const float step = std::min(f.sinceLeave + 2, 10);
            x -= 4 * step;
            y += step;
        } else if (!data->retro && f.sinceLeave < 0 && !f.backward && f.sinceClick == 33) {
            x -= 4;
            y += 1;
        } else if (!data->retro && f.enteringBackward && f.sinceLeave < 0) {
            const float step = std::clamp(int(std::min(f.tick, 24u)) - last, 0, 10);
            x = -160 + 4 * step;
            y = 60 - step;
        } else
            offset = slide(f, 0, last);
    }
    auto& q = dst.emplace_back();
    q.image = "driver/preview";
    q.vertices = {{{-128, 128, 0, 0}, {128, 128, 1, 0}, {128, -128, 1, 1}, {-128, -128, 0, 1}}};
    project(q, x * root + offset * root, y * root, 1.2f * root * wide, 1.2f * root);
}

void KartMenu::vehicle(DrawList& dst, const PageFrame& f, std::span<const int> ids, unsigned columns) const {
    check(ids.size() <= 12);
    const int count = int(ids.size());
    const auto& grid = data->grids[gridIndex(count, columns)];
    auto& state = data->vehicleState;
    state.advance(f, count, columns ? columns : count > 6 ? 2 : 1, false);
    for (int i = 0; i < count; ++i) {
        const int index = state.order[i];
        draw(dst, grid.parts, *grid.tracks, f, state.entries[index], grid.cells[index], grid.last, index, data->retro,
             Group::vehicle, ids[index]);
    }
}

void KartMenu::drift(DrawList& dst, const PageFrame& f, bool transmission) const {
    drift(dst, f, transmission, data->retro);
}

void KartMenu::drift(DrawList& dst, const PageFrame& f, bool transmission, bool mirror) const {
    check(!transmission || data->retro);
    auto& state = data->driftState;
    const int count = transmission ? 2 : 3;
    state.advance(f, count, count, true);
    for (int i = 0; i < count; ++i) {
        const auto index = state.order[i];
        const bool help = index == 2;
        const auto& parts = help ? data->help : (transmission ? data->transmission : data->drift)[index];
        draw(dst, parts, help ? data->icon : data->options, f, state.entries[index], data->pos[index], 4, index,
             data->retro, help ? Group::help : Group::drift, -1, mirror);
    }
}
}  // namespace native::menu
