#include "menu_single.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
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

void check(bool ok) {
    if (!ok) throw std::runtime_error("Invalid single player menu resource");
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
    std::string_view name() const {
        auto end = std::find(bytes.begin(), bytes.end(), 0);
        check(end != bytes.end());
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
    Curve scale, shade, base, shift, x, y, alpha;
    std::array<Curve, 6> text;
    explicit Animation(Block file, std::string_view light = {}) {
        file.sections(0x524c414e, [&](Block part) {
            if (part.word(0) != 0x70616931) return;
            for (unsigned i = 0; i < part.half(14); ++i) {
                auto target = part.at(part.word(std::size_t(part.word(16)) + 4 * i));
                const auto name = target.at(0, 20).name();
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
    enum Kind { background, movie, rim, shade, label, press, hover } kind = background;
    Quad quad;
    float x{}, y{}, rotation{};
    int strip = 0;
};
struct Button {
    float x{}, y{}, sx{}, sy{};
    int delay{};
    std::vector<Part> parts;
};

float fixed(float n) { return std::trunc(n * 64) / 64; }

void caption(Button& button, const Part& layer, const Font& font, std::u16string_view label, Block pane) {
    const auto lines = 1 + std::count(label.begin(), label.end(), u'\n');
    const auto height = pane.number(104);
    const float fit = std::min(1.f, pane.number(72) / (height * lines));
    const float h = (height / font.height * fit) * font.height;
    const float width = pane.number(100);
    float top = lines * .5f * h;
    for (;;) {
        const auto end = label.find(u'\n');
        const auto line = label.substr(0, end);
        float units = 0;
        for (auto c : line) units += font.lookup(c).advance;
        const float scale = std::min(width / font.width, pane.number(68) / std::max(1.f, units));
        float advance = 0;
        for (auto c : line) advance = std::fma(float(font.lookup(c).advance), scale, advance);
        // The writer lays out each line from zero and centers the finished run
        // before conversion to 1/64 units. Centering the pen first loses precision.
        const float center = -.5f * advance;
        float cursor = 0;
        for (auto c : line) {
            const auto& g = font.lookup(c);
            const auto& atlas = font.sheets.at(g.sheet);
            auto& q = button.parts.emplace_back(layer).quad;
            q.image = "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet);
            q.paint = Paint::glyph;
            const float x = std::fma(float(g.left), scale, cursor);
            const float l = fixed(center + x), r = fixed(center + std::fma(float(g.width), scale, x));
            const float t = fixed(top), b = fixed(top - h);
            const float u = float(g.x - 1) / atlas.width, v = float(g.y - 1) / atlas.height;
            const float u1 = u + float(g.width) / atlas.width, v1 = v + float(font.cellHeight) / atlas.height;
            q.vertices = {{{l, t, u, v}, {r, t, u1, v}, {r, b, u1, v1}, {l, b, u, v1}}};
            cursor = std::fma(float(g.advance), scale, cursor);
        }
        if (end == label.npos) break;
        label.remove_prefix(end + 1);
        top -= h;
    }
}

// The layout rotates its dark backing by one tenth of a degree, interpolating
// between consecutive 1/256-turn sine and cosine samples around its center.
void rotatePattern(Vertex& v, float degrees) {
    if (degrees == 0) return;
    check(degrees >= 0 && degrees < 360.f / 256);
    const float phase = degrees * (256.f / 360);
    const float sine = .024541f * phase, cosine = 1 - .000301f * phase;
    const float tx = .5f - .5f * cosine + .5f * sine;
    const float ty = .5f - (.5f * cosine + .5f * sine);
    const auto u = v.u, w = v.v;
    v.u = (u * cosine - w * sine) + tx;
    v.v = (u * sine + w * cosine) + ty;
}

Button loadButton(const MenuResources& files, const Font& font, bool retro, int mode) {
    const bool split = retro && (mode == 1 || mode == 4);
    const Block control{files.at(split ? "button/ctrl/PulTTTwo.brctr" : "button/ctrl/SingleTop.brctr")};
    check(control.word(0) == 0x62637472 && control.word(4) == 0x00020001);
    const std::string layout(control.at(control.half(16)).at(1).name());
    const auto variants = control.at(control.half(14));
    const unsigned index = split ? (mode == 1 ? 0 : 1) : mode;
    check(index < variants.half(2));
    auto variant = variants.at(variants.half(0) + 60 * index, 60);
    const auto wide = variant.at(32, 20);
    const auto labelIndex = variant.half(52);
    check(labelIndex < variants.half(6));
    const auto message = variants.at(variants.half(4) + 8 * labelIndex).word(4);
    const auto text = files.message(message);
    Button button{wide.number(0), wide.number(4), wide.number(12), wide.number(16), int(variant.number(8)), {}};
    Block model{files.at("button/blyt/" + layout + ".brlyt")}, textures, materials;
    float layer = wide.number(8);
    int strip = 0;
    model.sections(0x524c5954, [&](Block section) {
        const auto type = section.word(0);
        if (type == 0x74786c31) textures = section;
        if (type == 0x6d617431) materials = section;
        if (type == 0x70616e31) layer += section.number(44);
        const bool pic = type == 0x70696331;
        if ((!pic && type != 0x74787431) || !(section.byte(8) & 1)) return;
        const auto name = section.at(12, 16).name();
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
        } else if (name.starts_with("black_base") && name != "black_base_03") {
            part.kind = Part::movie;
            part.strip = strip++;
        }
        if (name.starts_with("black_base")) part.rotation = material.number(76);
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
            if (part.kind != Part::movie) rotatePattern(v, part.rotation);
        }
        button.parts.push_back(std::move(part));
    });
    check(strip == 4 && !button.parts.empty());
    return button;
}

float slide(const PageFrame& frame, int delay) {
    auto progress = [](int n) { return std::clamp(n, 0, 10) * .1f; };
    if (frame.sinceLeave >= 0)
        return frame.backward ? 608 * progress(frame.sinceLeave - 4 + delay)
                              : -608 * progress(frame.sinceLeave + 1 - delay);
    const int hold = frame.enteringBackward ? 6 - delay : 1 + delay;
    return (frame.enteringBackward ? -608 : 608) * (1 - progress(int(std::min(frame.tick, 16u)) - hold));
}

void movie(Quad& q, int mode, const Part& part, int view, const PageFrame& frame, bool retro, int whiteLevel) {
    const int strip = part.strip;
    const int time = int(std::min(frame.tick, 100u)) - frame.movieStart;
    const int alpha = retro ? 1 : std::clamp((time + 1 - 7 * mode) * 7, 1, 255);
    if (strip == 0) q.high = {whiteLevel, whiteLevel, whiteLevel, 255};
    for (auto& v : q.vertices) v.tint[3] = v.tint[3] * alpha / 255;
    // The previous page's movie is still bound for one off-screen submission
    // before the loading pattern and the first newly decoded frame.
    if (time < 0 && !(frame.enteringBackward && time == -2)) {
        if (strip != 0 || whiteLevel != 255)
            for (auto& v : q.vertices) rotatePattern(v, part.rotation);
        return;
    }
    q.image = "movie/single";
    q.paint = Paint::movie;
    q.wrapU = q.wrapV = Wrap::clamp;
    // The extra time trial button has just one cropped strip. Its three
    // remaining movie panes use the whole image.
    const float left = mode == 4 ? 0 : .5f * (view / 2) + .125f * strip;
    const float top = mode == 4 ? (strip ? 0.f : .8f) : .5f * (view % 2) + .125f * mode;
    for (unsigned i = 0; i < 4; ++i) {
        auto& v = q.vertices[i];
        v.u = left + ((i == 1 || i == 2) ? (mode == 4 ? 1.f : .125f) : 0);
        v.v = i < 2 ? top : (mode == 4 ? 1 : top + .125f);
    }
}
}  // namespace

struct SingleMenu::Data {
    bool retro;
    std::array<Button, 5> buttons;
    Animation idle, select, selected, release, scroll, press, hover;

    static Block animation(const MenuResources& files, const char* name) {
        const std::string base = "button/anim/common_w129_movie_button_single_top_";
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
        for (int i = 0; i < (mod ? 5 : 4); ++i) buttons[i] = loadButton(files, font, mod, i);
    }
};

SingleMenu::SingleMenu(bool retro, const Font& normal, const MenuResources& files)
    : data(std::make_shared<Data>(retro, normal, files)) {}

void SingleMenu::State::advance(const PageFrame& f, bool retro) {
    if (f.tick == tick) return;
    if (!f.tick || f.tick != tick + 1) {
        *this = State{};
        if (!retro) order = {2, 3, 6, 1, 0, 4, 5};
        if (f.focus >= 0 && f.focus < 6) {
            auto& b = buttons[f.focus];
            b.hover = {Hover::State::selected, float((f.tick + 1) % 92)};
            b.scroll = f.tick % 199;
        }
    } else {
        for (int i = 0; i < 6; ++i) {
            auto& b = buttons[i];
            const auto old = b.hover.state;
            const bool focus = i == f.focus;
            b.hover.advance(focus, i == 5 ? 5 : 6, 100, 92);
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
    if (f.focus >= 0 && f.focus < 5) movieView = f.focus == 4 ? 1 : f.focus;
    // Re-sort the previous drawing order. A released control stays raised
    // until its shrinking animation has finished.
    auto raised = [&](int i) { return i < 6 && buttons[i].hover.state != Hover::State::free; };
    const auto end = order.begin() + (retro ? 7 : 5);
    for (auto i = order.begin(); i != end; ++i) {
        auto next = std::min_element(i, end, [&](int l, int r) { return raised(l) < raised(r); });
        std::iter_swap(i, next);
    }
    tick = f.tick;
}

void SingleMenu::draw(DrawList& dst, const PageFrame& f, const std::function<void(int)>& extras) const {
    const auto& d = *data;
    state.advance(f, d.retro);
    constexpr float root = 1.000000119f;
    for (int i = 0; i < (d.retro ? 7 : 5); ++i) {
        const int mode = state.order[i];
        if (mode >= 5) {
            if (extras) extras(mode);
            continue;
        }
        const auto& layout = d.buttons[mode];
        const auto& b = state.buttons[mode];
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
        const float parentX = (layout.x + slide(f, layout.delay)) * root;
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
                    movie(q, mode, part, state.movieView, f, d.retro, level);
                    break;
                case Part::rim:
                    for (auto& v : q.vertices) v.u += shift;
                    break;
                case Part::shade:
                    for (auto& v : q.vertices) v.tint[3] = shade;
                    break;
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
