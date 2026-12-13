#include "menu_class.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <source_location>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "prompt/animation/prompt_animation.hpp"

namespace native::menu {
namespace {
using Hover = port::license::Hover;
using prompt::detail::Key;
using prompt::detail::opacity;
using prompt::detail::sample;

void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Invalid class menu resource line " + std::to_string(where.line()));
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

// BRLAN curves for the button, the rim and the two independent caption flashes.
struct Animation {
    Curve scale, shade, base, shift, icon, x, y, alpha;
    std::array<Curve, 6> text;
    explicit Animation(Block file, std::string_view light = {}) {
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
                        if (type == 0x524c4d43 && channel == 8 && name == "kinoko_set_p") dest = &icon;
                        if (type == 0x524c5453 && channel == 0 && name == "fuchi_pattern") dest = &shift;
                        if (type == 0x524c4d43 && name == "text" && channel >= 4 && channel < 11 && channel != 7)
                            dest = &text[channel - (channel < 7 ? 4 : 5)];
                        if (name == light) {
                            if (type == 0x524c5041 && channel == 6) dest = &x;
                            if (type == 0x524c5041 && channel == 7) dest = &y;
                            if (type == 0x524c5643 && channel == 16) dest = &alpha;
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

struct Part {
    enum Kind { background, movie, rim, shade, icon, label, press, hover } kind = background;
    Quad quad;
    float x{}, y{};
};
struct Button {
    float x{}, y{}, sx{}, sy{};
    int delay{};
    std::vector<Part> parts;
};

float fixed(double n) { return float(std::trunc(n * 64) / 64); }

void glyph(Button& button, const Part& layer, const Font& font, char16_t c, float l, float r, double t, double b,
           bool icon = false) {
    const auto& g = font.lookup(c);
    const auto& atlas = font.sheets.at(g.sheet);
    auto& q = button.parts.emplace_back(layer).quad;
    q.image = icon ? "font/tt_kart_extension_font.brfnt#" : "font/kart_kanji_font.brfnt#";
    q.image += std::to_string(g.sheet);
    q.paint = icon ? Paint::icon : Paint::glyph;
    if (icon) {
        q.low = clear;
        q.high = white;
    }
    const float u = float(g.x - 1) / atlas.width, v = float(g.y - 1) / atlas.height;
    const float u1 = u + float(g.width) / atlas.width, v1 = v + float(font.cellHeight) / atlas.height;
    q.vertices = {{{fixed(l), fixed(t), u, v},
                   {fixed(r), fixed(t), u1, v},
                   {fixed(r), fixed(b), u1, v1},
                   {fixed(l), fixed(b), u, v1}}};
}

void caption(Button& button, const Part& layer, const Font& font, std::u16string_view label, Block pane) {
    // The mod inserts a full-size space before the second line's size change.
    // It contributes to both line height and alignment, despite having no ink.
    struct Letter {
        char16_t code;
        float size;
    };
    struct Line {
        std::vector<Letter> text;
        float width = 0, height = 0;
    };
    std::array<Line, 2> lines;
    unsigned line = 0;
    float size = 1;
    for (std::size_t i = 0; i < label.size(); ++i) {
        const auto c = label[i];
        if (c == u'\n') {
            check(++line < lines.size());
            continue;
        }
        if (c == 0x1a) {
            check(i + 3 < label.size() && label[i + 1] == 0x800 && label[i + 2] == 0 && label[i + 3] > 0 &&
                  label[i + 3] <= 100);
            size = float(label[i + 3]) / 100.f;
            i += 3;
            continue;
        }
        auto& row = lines[line];
        row.text.push_back({c, size});
        row.height = std::max(row.height, size);
        row.width = std::fma(float(font.lookup(c).advance), size, row.width);
    }
    check(line == 1 && lines[0].height > 0 && lines[1].height > 0);
    const float width = pane.number(100), height = pane.number(104);
    const float units = std::max(lines[0].width, lines[1].width);
    const float sx = std::min(width / font.width, pane.number(68) / std::max(1.f, units));
    const float fit = std::min(1.f, pane.number(72) / (height * (lines[0].height + lines[1].height)));
    const float sy = height / font.height * fit;
    // Preserve the fractional font height through the final 1/64-unit conversion.
    const double h = double(sy) * font.height;
    double top = (lines[0].height + lines[1].height) * h * .5f;
    for (const auto& row : lines) {
        const float advance = row.width * sx;
        float cursor = 0;
        const float center = -.5f * advance;
        for (auto s : row.text) {
            const auto& g = font.lookup(s.code);
            const float scale = sx * s.size;
            const float x = std::fma(float(g.left), scale, cursor);
            const float right = std::fma(float(g.left + g.width), scale, cursor);
            const double y = top - font.ascent * sy * (row.height - s.size);
            glyph(button, layer, font, s.code, center + x, center + right, y, y - h * s.size);
            cursor = std::fma(float(g.advance), scale, cursor);
        }
        top -= row.height * h;
    }
}

Block variant(Block control, unsigned index) {
    check(control.word(0) == 0x62637472 && control.word(4) == 0x00020001);
    auto variants = control.at(control.half(14));
    check(index < variants.half(2));
    return variants.at(variants.half(0) + 60 * index, 60);
}

std::array<std::string, 4> artwork(const MenuResources& files) {
    const Block extra{files.at("button/blyt/class_select_menu_ikinoko4_common.brlyt")};
    std::array<std::string, 4> images;
    extra.sections(0x524c5954, [&](Block part) {
        if (part.word(0) != 0x74786c31) return;
        check(part.half(8) == images.size());
        for (unsigned i = 0; i < images.size(); ++i) {
            images[i] = "button/timg/";
            images[i] += part.at(12).at(part.word(12 + 8 * i)).name();
            check(files.contains(images[i]));
        }
    });
    check(!images[0].empty());
    return images;
}

Button loadButton(const MenuResources& files, const Font& font, bool retro, unsigned rows, unsigned index, int id,
                  const std::string& image) {
    const Block control{files.at(rows == 4 ? "button/ctrl/ClassSelect2.brctr" : "button/ctrl/ClassSelect.brctr")};
    const auto position = variant(control, index);
    const auto wide = position.at(32, 20);
    const std::string layout(control.at(control.half(16)).at(1).name());
    const auto text = files.message(0xbbe + id);
    Button button{wide.number(0), wide.number(4), wide.number(12), wide.number(16), int(position.number(8)), {}};
    Block model{files.at("button/blyt/" + layout + ".brlyt")}, textures, materials;
    float layer = wide.number(8);
    unsigned layers = 0;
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
        auto& q = part.quad;
        q.layer = (layer + section.number(44)) / 20;
        q.low = material.color(20);
        q.high = material.color(28);
        if (!pic) {
            if (name == "text") part.kind = Part::label;
            if (name == "text_light_01") part.kind = Part::press;
            if (name == "text_light_02") part.kind = Part::hover;
            q.multiply[3] = section.byte(10);
            caption(button, part, font, text, section);
            ++layers;
            return;
        }
        const auto texture = material.half(64);
        check(texture < textures.half(8) && section.byte(94) == 1);
        q.image = "button/timg/";
        q.image += textures.at(12).at(textures.word(12 + 8 * texture)).name();
        q.wrapU = q.wrapV = Wrap::repeat;
        if (name == "fuchi_pattern") {
            part.kind = Part::rim;
            q.low = retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255};
            q.high = retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255};
        } else if (name == "color_down") {
            part.kind = Part::shade;
        } else if (name == "black_base") {
            part.kind = Part::movie;
        } else if (name == "kinoko_set_p") {
            part.kind = Part::icon;
            q.image = image;
            q.wrapU = q.wrapV = Wrap::clamp;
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
            if (part.kind != Part::shade) v.tint[3] = v.tint[3] * section.byte(10) / 255;
        }
        button.parts.push_back(std::move(part));
    });
    check(layers == 4 && !button.parts.empty());
    return button;
}

Button loadHint(const MenuResources& files, const Font& font, const Font& extension, bool retro, unsigned sprite) {
    const Block control{files.at("control/ctrl/ClassChange.brctr")};
    const auto position = variant(control, 0);
    const auto wide = position.at(32, 20);
    const std::string layout(control.at(control.half(16)).at(1).name());
    const Block model{files.at("control/blyt/" + layout + ".brlyt")};
    const auto prompt = files.message(0xbc4);
    const auto cycle = files.message(retro ? 0x901 : 0x902);
    check(prompt.size() > 4 && prompt[0] == 0x1a && prompt[1] == 0x802 && cycle.size() == 7 && cycle[1] == 0xe03);
    const auto marker = cycle[3 + 2 * sprite];
    const std::u16string_view word(prompt.data() + 4, prompt.size() - 4);
    Button button{wide.number(0), wide.number(4), wide.number(12), wide.number(16), int(position.number(8)), {}};
    Block materials;
    model.sections(0x524c5954, [&](Block p) {
        if (p.word(0) == 0x6d617431) materials = p;
        if (p.word(0) != 0x74787431) return;
        check(p.half(80) < materials.half(8));
        const auto material = materials.at(materials.word(12 + 4 * p.half(80)));
        Part layer;
        layer.x = p.number(36);
        layer.y = p.number(40);
        layer.quad.low = material.color(20);
        layer.quad.high = material.color(28);
        const float width = p.number(100), height = p.number(104);
        const float text = width / font.width, buttonScale = width / extension.width;
        const float gap = font.ascent * (height / font.height) - extension.ascent * (height / extension.height);
        const float top = .5f * (height + gap);
        const float iconTop = top - gap;
        const auto& mark = extension.lookup(marker);
        const float skip = mark.advance * buttonScale;
        float advance = skip;
        for (auto c : word) advance = std::fma(float(font.lookup(c).advance), text, advance);
        const float center = -.5f * advance;
        float cursor = skip;
        for (auto c : word) {
            const auto& g = font.lookup(c);
            const float x = std::fma(float(g.left), text, cursor);
            glyph(button, layer, font, c, center + x, center + std::fma(float(g.width), text, x), top, top - height);
            cursor = std::fma(float(g.advance), text, cursor);
        }
        const float x = center + mark.left * buttonScale;
        glyph(button, layer, extension, marker, x, x + mark.width * buttonScale, iconTop, iconTop - height, true);
    });
    check(!button.parts.empty());
    return button;
}

float slide(const PageFrame& frame, int delay, int count) {
    auto progress = [](int n) { return std::clamp(n, 0, 10) * .1f; };
    const int last = count == 4 ? 5 : 3;
    if (frame.sinceLeave >= 0)
        return frame.backward ? 608 * progress(frame.sinceLeave + 1 - last + delay)
                              : -608 * progress(frame.sinceLeave + 1 - delay);
    const int hold = 1 + (frame.enteringBackward ? last - delay : delay);
    return (frame.enteringBackward ? -608 : 608) * (1 - progress(int(std::min(frame.tick, 16u)) - hold));
}

void movie(Quad& q, int strip, const PageFrame& frame, int level, unsigned reset) {
    const int time = int(std::min(frame.tick, 100u)) - frame.movieStart;
    const int age = reset ? int(std::min(frame.tick - reset, 40u)) : time + 1 - 7 * strip;
    const int alpha = std::clamp(age * 7, 1, 255);
    q.high = {level, level, level, 255};
    for (auto& v : q.vertices) v.tint[3] = alpha;
    // One off-screen submission still has the previous movie bound.
    if (time < 0 && time != -2) {
        if (level != 255) {
            constexpr float sine = .05233427f, cosine = .9985943f;
            for (auto& v : q.vertices) {
                const float u = v.u, w = v.v;
                v.u = (u * cosine - w * sine) + (.5f - .5f * cosine + .5f * sine);
                v.v = (u * sine + w * cosine) + (.5f - .5f * sine - .5f * cosine);
            }
        }
        return;
    }
    q.image = "movie/class";
    q.paint = Paint::movie;
    q.wrapU = q.wrapV = Wrap::clamp;
    for (unsigned i = 0; i < 4; ++i) {
        auto& v = q.vertices[i];
        v.u = i == 1 || i == 2 ? 1.f : 0.f;
        v.v = (strip + (i >= 2)) * (1.f / 6);
    }
}
}  // namespace

struct ClassMenu::Data {
    bool retro;
    std::array<std::array<Button, 6>, 2> buttons;
    std::array<Button, 2> hint;
    Animation idle, select, selected, release, scroll, press, hover;
    static Block animation(const MenuResources& files, const char* name) {
        const std::string base = "button/anim/common_w012_class_";
        return {files.at(base + name + ".brlan")};
    }
    Data(bool mod, const Font& font, const MenuResources& files)
        : retro(mod),
          idle(animation(files, "free")),
          select(animation(files, "free_to_select")),
          selected(animation(files, "select")),
          release(animation(files, "select_to_free")),
          scroll(animation(files, "fuchi_check_loop")),
          press(animation(files, "text_light_01_ok"), "text_light_01"),
          hover(animation(files, "text_light_02_select"), "text_light_02") {
        const auto images = artwork(files);
        for (unsigned n = 3; n <= 4; ++n)
            for (unsigned row = 0; row < n; ++row) {
                unsigned original = mod ? n - 1 - row : row;
                for (unsigned id = original; id < 6; id += 4)
                    buttons[n - 3][id] = loadButton(files, font, mod, n, row, id, images[row]);
            }
        const auto extension = readFont(files.at("tt_kart_extension_font.brfnt"));
        for (unsigned i = 0; i < hint.size(); ++i) hint[i] = loadHint(files, font, extension, mod, i);
    }
};
ClassMenu::ClassMenu(bool retro, const Font& normal, const MenuResources& files)
    : data(std::make_shared<Data>(retro, normal, files)) {}

void ClassMenu::State::advance(const PageFrame& f, int count, unsigned sectionAge) {
    if (rows != count || sectionAge < lastAge) {
        *this = State{};
        rows = count;
        if (count == 3) order = {2, 4, 5, 1, 0, 3};
    }
    if (f.tick == tick) return;
    lastAge = sectionAge;
    // The section retains the control list when another page covers it. Reopening
    // restarts animation but keeps the previous order among controls at equal depth.
    if (!f.tick || f.tick != tick + 1) {
        buttons = {};
        if (f.focus >= 0 && f.focus < count) {
            auto& b = buttons[f.focus];
            b.hover = {Hover::State::selected, float((f.tick + 1) % 92)};
            b.scroll = f.tick % 199;
        }
    } else {
        for (int i = 0; i < count; ++i) {
            auto& b = buttons[i];
            const auto old = b.hover.state;
            const bool focus = i == f.focus;
            b.hover.advance(focus, 6, 100, 92);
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
    auto raised = [&](int i) { return i < count && buttons[i].hover.state != Hover::State::free; };
    const auto end = order.begin() + count + 2;
    for (auto i = order.begin(); i != end; ++i) {
        auto next = std::min_element(i, end, [&](int l, int r) { return raised(l) < raised(r); });
        std::iter_swap(i, next);
    }
    tick = f.tick;
}
void ClassMenu::draw(DrawList& dst, const PageFrame& f, const std::function<void()>& back, unsigned sectionAge) const {
    constexpr int pal[]{0, 1, 2};
    constexpr int mod[]{3, 2, 5, 4};
    const auto choices = data->retro ? std::span<const int>(mod) : std::span<const int>(pal);
    draw(dst, f, back, choices, data->retro, sectionAge);
}

void ClassMenu::draw(DrawList& dst, const PageFrame& f, const std::function<void()>& back, std::span<const int> choices,
                     bool showSwitch, unsigned sectionAge) const {
    const auto& d = *data;
    check(choices.size() == 3 || choices.size() == 4);
    const int count = int(choices.size());
    state.advance(f, count, sectionAge);
    constexpr float root = 1.000000119f;
    for (int i = 0; i < count + 2; ++i) {
        const int mode = state.order[i];
        if (mode == 5) {
            if (back) back();
            continue;
        }
        if (mode == 4) {
            if (!showSwitch) continue;
            const auto& hint = d.hint[(sectionAge ? sectionAge + 1 : f.tick + 3) / 30 % 2];
            const float tx = (hint.x + slide(f, hint.delay, count)) * root, ty = hint.y * root;
            const float sx = hint.sx * root * (608.f / 832), sy = hint.sy * root;
            for (const auto& part : hint.parts) {
                auto& q = dst.emplace_back(part.quad);
                for (auto& v : q.vertices) {
                    const float x = v.x * sx + (part.x * sx + tx), y = v.y * sy + (part.y * sy + ty);
                    v.x = (x * (1.f / 304) * 304 + 304) * (2.f / 640) - 1;
                    v.y = (y * (1.f / 228) * -228 + 228) * (2.f / 528) - 1;
                }
            }
            continue;
        }
        const auto& layout = d.buttons[count - 3].at(choices[mode]);
        check(!layout.parts.empty());
        auto& b = state.buttons[mode];
        // Replacing a vehicle restriction restarts just that row's preview fade.
        // Retro keeps its movie strips in visual order despite changing label IDs.
        const int strip = d.retro ? mode : choices[mode];
        if (b.movieStrip >= 0 && b.movieStrip != strip) b.movieReset = f.tick;
        b.movieStrip = strip;
        const Animation* anim = &d.idle;
        switch (b.hover.state) {
            case Hover::State::free:
                break;
            case Hover::State::selecting:
                anim = &d.select;
                break;
            case Hover::State::selected:
                anim = &d.selected;
                break;
            case Hover::State::releasing:
                anim = &d.release;
                break;
        }
        const auto t = b.hover.frame;
        const float scale = anim->scale.at(t);
        const float parentX = (layout.x + slide(f, layout.delay, count)) * root;
        const float parentY = layout.y * root;
        const float sx = layout.sx * root * (608.f / 832) * scale, sy = layout.sy * root * scale;
        const float shift = (.5f + d.scroll.shift.at(b.scroll)) - .5f;
        const int click = f.focus == mode && !f.backward ? f.sinceClick + 1 : 0;
        const int level = opacity(anim->base.at(t));
        const int shade = opacity(anim->shade.at(t));
        Color low = clear, high = white;
        for (int j = 0; j < 3; ++j) {
            low[j] = opacity(anim->text[j].at(t));
            high[j] = opacity(anim->text[j + 3].at(t));
        }
        for (const auto& part : layout.parts) {
            auto& q = dst.emplace_back(part.quad);
            float xScale = sx, yScale = sy;
            switch (part.kind) {
                case Part::movie:
                    movie(q, strip, f, level, b.movieReset);
                    if(q.paint==Paint::movie && b.hover.state==Hover::State::free)
                        q.multiply={127,127,127,255};
                    break;
                case Part::rim:
                    for (auto& v : q.vertices) v.u += shift;
                    break;
                case Part::shade:
                    for (auto& v : q.vertices) v.tint[3] = shade;
                    break;
                case Part::icon: {
                    int brightness = opacity(anim->icon.at(t));
                    q.high = {brightness, brightness, brightness, 255};
                    break;
                }
                case Part::label:
                    q.low = low;
                    q.high = high;
                    break;
                case Part::press:
                case Part::hover: {
                    const bool pressed = part.kind == Part::press;
                    const float age = pressed ? float(click) : float(b.flash);
                    const auto& light = pressed ? d.press : d.hover;
                    if (age > 0) {
                        xScale *= light.x.at(age);
                        yScale *= light.y.at(age);
                        q.multiply[3] = opacity(light.alpha.at(age));
                    }
                    break;
                }
                case Part::background:
                    break;
            }
            const float tx = part.x * sx + parentX, ty = part.y * sy + parentY;
            for (auto& v : q.vertices) {
                const float x = v.x * xScale + tx, y = v.y * yScale + ty;
                v.x = (x * (1.f / 304) * 304 + 304) * (2.f / 640) - 1;
                v.y = (y * (1.f / 228) * -228 + 228) * (2.f / 528) - 1;
            }
        }
    }
}
}  // namespace native::menu
