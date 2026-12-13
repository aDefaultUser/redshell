#include "menu_driver.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "driver/driver_model.hpp"
#include "prompt/animation/prompt_animation.hpp"
#include "prompt/fonts/message.hpp"

namespace native::menu {
namespace {
using Hover = port::license::Hover;
using prompt::detail::Key;
using prompt::detail::opacity;
using prompt::detail::sample;

void check(bool ok) {
    if (!ok) throw std::runtime_error("Invalid driver selection resource");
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

// BRLAN curves for the button, the rim and the two independent portrait flashes.
struct Animation {
    Curve scale, shade, portraitShade, shift, x, y, alpha;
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
                        if (type == 0x524c5643 && channel == 16 && name == "chara_c_down") dest = &portraitShade;
                        if (type == 0x524c5453 && channel == 0 && name == "fuchi_pattern") dest = &shift;
                        if (name == light) {
                            const unsigned first = name == "chara_light_02" ? 8 : 6;
                            if (type == 0x524c5041 && channel == first) dest = &x;
                            if (type == 0x524c5041 && channel == first + 1) dest = &y;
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

constexpr float root = 1.000000119f;
constexpr float aspect = 608.f / 832;
constexpr Color accent(bool retro) { return retro ? Color{230, 230, 230, 253} : Color{232, 212, 0, 255}; }

struct Control {
    std::string layout;
    float x{}, y{}, z{}, sx{}, sy{};
    int delay{};
};

Control control(const MenuResources& files, const std::string& path, unsigned index = 0) {
    const Block file{files.at(path + ".brctr")};
    check(file.word(0) == 0x62637472 && file.word(4) == 0x00020001);
    const auto variants = file.at(file.half(14));
    check(index < variants.half(2));
    const auto item = variants.at(variants.half(0) + 60 * index, 60);
    const auto wide = item.at(32, 20);
    const auto name = file.at(file.half(16)).at(1).name();
    return {std::string(name), wide.number(0),  wide.number(4),     wide.number(8),
            wide.number(12),   wide.number(16), int(item.number(8))};
}

struct Part {
    enum Kind { background, base, rim, shade, portraitShade, press, hover } kind = background;
    Quad quad;
    float x{}, y{}, sx{}, sy{};
    bool corrected{}, portrait{};
};
struct Panel {
    Control position;
    std::vector<Part> parts;
};

float fixed(float n) { return std::trunc(n * 64) / 64; }

void caption(Panel& panel, const Part& layer, const Font& font, std::u16string_view label, Block pane) {
    const float width = pane.number(100), height = pane.number(104);
    const float fit = std::min(1.f, pane.number(72) / height);
    const float h = (height / font.height * fit) * font.height;
    const float natural = width / font.width, bound = pane.number(68);
    float length = 0;
    for (auto c : label) length += natural * font.lookup(c).advance;
    const float scale = length > bound ? bound / length : 1;
    const float center = -.5f * bound + .5f * std::max(0.f, bound - length);
    float cursor = 0;
    for (auto c : label) {
        const auto& g = font.lookup(c);
        const auto& atlas = font.sheets.at(g.sheet);
        auto& q = panel.parts.emplace_back(layer).quad;
        q.image = "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet);
        q.paint = Paint::glyph;
        // Resolve the bearing relative to this glyph's advance before
        // shrinking the complete line and quantizing to 1/64 units.
        const float advance = natural * g.advance;
        auto position = [&](int offset) {
            const float bearing = g.advance ? advance * offset / g.advance : natural * offset;
            return fixed(center + scale * (cursor + bearing));
        };
        const float l = position(g.left), r = position(g.left + g.width);
        const float t = fixed(.5f * h), b = -t;
        const float u = float(g.x - 1) / atlas.width, v = float(g.y - 1) / atlas.height;
        const float u1 = u + float(g.width) / atlas.width, v1 = v + float(font.cellHeight) / atlas.height;
        q.vertices = {{{l, t, u, v}, {r, t, u1, v}, {r, b, u1, v1}, {l, b, u, v1}}};
        cursor += advance;
    }
}

enum class Layout { button, name, credit, model };

Panel loadPanel(const MenuResources& files, Control placement, bool retro, Layout layout, const Font& font,
                std::u16string_view label = {}, const std::string& portrait = {}) {
    Panel panel{std::move(placement), {}};
    const std::string folder = layout == Layout::button ? "button/" : layout == Layout::model ? "model/" : "control/";
    const Block model{files.at(folder + "blyt/" + panel.position.layout + ".brlyt")};
    Block textures, materials;
    int plateAlpha = 255;
    model.sections(0x524c5954, [&](Block section) {
        const auto type = section.word(0);
        if (type == 0x74786c31) textures = section;
        if (type == 0x6d617431) materials = section;
        if (type == 0x70616e31 && section.at(12, 16).name(true) == "mii_name_null") plateAlpha = section.byte(10);
        const bool pic = type == 0x70696331;
        if (!pic && type != 0x74787431) return;
        const auto name = section.at(12, 16).name(true);
        const bool prompt = name.starts_with("cc_");
        if (layout == Layout::credit && (prompt || name.starts_with("black_parts_t_"))) return;
        if (prompt ? (name != "cc_prev_wh" && name != "cc_next_wh")
                   : (!(section.byte(8) & 1) || name.starts_with("ok_")))
            return;
        const auto id = section.half(pic ? 92 : 80);
        check(id < materials.half(8));
        const auto material = materials.at(materials.word(12 + 4 * id));
        Part part;
        part.x = section.number(36);
        part.y = section.number(40);
        part.sx = section.number(60);
        part.sy = section.number(64);
        part.corrected = section.byte(8) & 4;
        auto& q = part.quad;
        q.layer = (panel.position.z + section.number(44)) / 20;
        q.low = material.color(20);
        q.high = material.color(28);
        if (!pic) {
            check(layout == Layout::name || layout == Layout::credit);
            caption(panel, part, font, label, section);
            return;
        }
        const auto texture = material.half(64);
        check(texture < textures.half(8) && section.byte(94) == 1);
        q.image = folder + "timg/";
        q.image += textures.at(12).at(textures.word(12 + 8 * texture)).name();
        if (material.byte(66) == 1) q.wrapU = Wrap::repeat;
        if (material.byte(67) == 1) q.wrapV = Wrap::repeat;
        if (name == "fuchi_pattern") {
            part.kind = Part::rim;
            q.low = retro ? Color{255, 255, 255, 253} : Color{255, 255, 0, 255};
            q.high = retro ? Color{205, 205, 205, 253} : Color{210, 170, 0, 255};
        } else if (name == "black_base") {
            part.kind = Part::base;
        } else if (name == "color_down") {
            part.kind = Part::shade;
        } else if (name.starts_with("chara")) {
            q.image = portrait;
            part.portrait = true;
            if (name == "chara_c_down") part.kind = Part::portraitShade;
            if (name == "chara_light_01") part.kind = Part::press;
            if (name == "chara_light_02") part.kind = Part::hover;
        } else if (name.starts_with("black_parts_t_")) {
            q.low = q.high = accent(retro);
        } else if (layout == Layout::model) {
            q.image = "driver/preview";
        }
        const auto w = section.number(68), h = section.number(72);
        const auto pivot = section.byte(9);
        const auto left = -.5f * (pivot % 3) * w, top = .5f * (pivot / 3) * h;
        const bool plate = (layout == Layout::name || layout == Layout::credit) && !prompt;
        const float offsetV = name.starts_with("line_t") ? material.number(72) : 0;
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned corner = i < 2 ? i : 5 - i;
            auto& v = q.vertices[i];
            v.x = left + (corner % 2 ? w : 0);
            v.y = top - (corner / 2 ? h : 0);
            v.u = section.number(96 + corner * 8);
            v.v = section.number(100 + corner * 8) + offsetV;
            if (layout != Layout::model) {
                for (int k = 0; k < 4; ++k) v.tint[k] = section.byte(76 + corner * 4 + k);
                v.tint[3] = v.tint[3] * (plate ? plateAlpha : section.byte(10)) / 255;
            }
        }
        panel.parts.push_back(std::move(part));
    });
    check(!panel.parts.empty());
    return panel;
}

std::string portraitPath(int driver) {
    constexpr const char* names[] = {"mario",      "baby_peach", "waluigi",  "koopa",      "baby_daisy", "karon",
                                     "baby_mario", "luigi",      "kinopio",  "donky",      "yoshi",      "wario",
                                     "baby_luigi", "kinopico",   "noko",     "daisy",      "peach",      "catherine",
                                     "didy",       "teresa",     "koopa_jr", "hone_koopa", "funky",      "roseta",
                                     "mii_suit_a", "mii_suit_b", "hatena"};
    // Alternate body sizes and genders select the same outfit icon.
    const int index = driver < 0 ? 26 : driver < 24 ? driver : 24 + (driver - 24) % 6 / 2;
    check(index >= 0 && index < int(std::size(names)));
    return std::string("button/timg/tt_") + names[index] + "_64x64.tpl";
}

float slide(const PageFrame& frame, int delay, int lastDelay) {
    auto progress = [](int n) { return std::clamp(n, 0, 10) * .1f; };
    if (frame.sinceLeave >= 0)
        return frame.backward ? 608 * progress(frame.sinceLeave + 1 - lastDelay + delay)
                              : -608 * progress(frame.sinceLeave + 1 - delay);
    const int hold = 1 + (frame.enteringBackward ? lastDelay - delay : delay);
    return (frame.enteringBackward ? -608 : 608) * (1 - progress(int(std::min(frame.tick, 32u)) - hold));
}

void project(Quad& q, const Part& part, float x, float y, float sx, float sy, float scaleX = 1, float scaleY = 1) {
    const float tx = part.x * sx + x, ty = part.y * sy + y;
    const float xs = sx * (part.sx * scaleX * (part.corrected ? aspect : 1.f)), ys = sy * (part.sy * scaleY);
    for (auto& v : q.vertices) {
        const float localX = v.x * xs + tx, localY = v.y * ys + ty;
        v.x = (localX * (1.f / 304) * 304 + 304) * (2.f / 640) - 1;
        v.y = (localY * (1.f / 228) * -228 + 228) * (2.f / 528) - 1;
    }
}

void drawPanel(DrawList& dst, const Panel& panel, float offset) {
    const auto& p = panel.position;
    const float x = (p.x + offset) * root, y = p.y * root;
    for (const auto& part : panel.parts) {
        auto& q = dst.emplace_back(part.quad);
        project(q, part, x, y, p.sx * root * (part.corrected ? 1.f : aspect), p.sy * root);
    }
}

}  // namespace

struct NamePlate::Data {
    Panel panel, credit;
    Data(bool retro, const Font& font, const MenuResources& files, std::string_view path, std::u16string_view label,
         std::u16string_view author) {
        const bool driver = retro && path == "control/ctrl/CharacterSelectName";
        auto placement = control(files, driver ? "control/ctrl/RharacterSelectName" : std::string(path));
        panel = loadPanel(files, placement, retro, Layout::name, font, label);
        if (!author.empty()) {
            // The author has a second, shorter copy of the label, with the
            // color accents and costume prompts hidden.
            placement.sx *= .8f * 1.21f;
            placement.sy *= .8f;
            placement.y -= 26.1f;
            credit = loadPanel(files, placement, retro, Layout::credit, font, author);
        }
    }
};

NamePlate::NamePlate(bool retro, const Font& normal, const MenuResources& files, std::string_view controlPath,
                     std::u16string_view label, std::u16string_view author)
    : data(std::make_shared<Data>(retro, normal, files, controlPath, label, author)) {}

void NamePlate::draw(DrawList& dst, float slide) const {
    drawPanel(dst, data->panel, slide);
    if (!data->credit.parts.empty()) drawPanel(dst, data->credit, slide * data->panel.position.sx);
}

struct DriverMenu::Data {
    port::driver::Roster roster;
    int count, lastDelay{};
    Control grid;
    Panel preview;
    std::array<Panel, 27> buttons;
    struct Costume {
        NamePlate label;
        std::string portrait;
    };
    std::array<std::vector<Costume>, 27> costumes;
    port::driver::CostumeCounts counts{};
    Textures portraits;
    std::array<int, 27> order{};
    std::string prefix, layout;
    Animation idle, select, selected, release, scroll, press, hover;

    Block animation(const MenuResources& files, const char* name) const {
        return {files.at("button/anim/" + layout + "_" + name + ".brlan")};
    }
    Data(const port::driver::Roster& players, const Font& font, const MenuResources& files, std::u16string_view miiName,
         const std::filesystem::path& modDir)
        : roster(players),
          count(roster.count() + int(roster.retro)),
          grid(control(files, "control/ctrl/CharacterSelectNULL")),
          prefix("button/ctrl/CharacterSelect" + std::to_string(roster.columns()) + "_"),
          layout(control(files, prefix + "0").layout),
          idle(animation(files, "free")),
          select(animation(files, "free_to_select")),
          selected(animation(files, "select")),
          release(animation(files, "select_to_free")),
          scroll(animation(files, "fuchi_check_loop")),
          press(animation(files, "chara_light_01_ok"), "chara_light_01"),
          hover(animation(files, "chara_light_02_select"), "chara_light_02") {
        const bool retro = roster.retro;
        auto plate = control(files, "control/ctrl/CharacterSelectName");
        auto model = control(files, "model/ctrl/CharacterSelectModel");
        preview = loadPanel(files, model, retro, Layout::model, font);
        for (auto& part : preview.parts) part.x += plate.x;
        const int groupSize = roster.columns() * 2;
        check(count > 0 && count <= int(buttons.size()));
        for (int i = 0; i < count; ++i) {
            // The extra question mark occupies a slot but cannot receive focus.
            const int visual = i == roster.count() ? i : roster.index(i);
            check(visual >= 0 && visual < count);
            order[i] = visual;
            const int id = i == roster.count() ? -1 : roster.driver(visual);
            const auto path = portraitPath(id);
            check(files.contains(path));
            auto place = control(files, prefix + std::to_string(i / groupSize), i % groupSize);
            lastDelay = std::max(lastDelay, place.delay);
            buttons[visual] = loadPanel(files, place, retro, Layout::button, font, {}, path);
        }
        counts.fill(1);
        for (int i = 0; i < roster.count(); ++i) {
            const int id = roster.driver(i);
            if (id < 0) continue;
            std::u16string text;
            if (id >= 24)
                text = miiName;
            else if (id >= 0)
                text = files.message(port::driver::message(id), "message/Common.bmg");
            constexpr auto path = "control/ctrl/CharacterSelectName";
            costumes[i].push_back({NamePlate(retro, font, files, path, text), {}});
            if (!retro || id >= 24 || !files.contains("message/CharaRR.bmg")) continue;
            const auto& bank = files.at("message/CharaRR.bmg");
            auto message = [&](unsigned number) {
                auto value = readMessage(bank, number);
                if (value.starts_with(u'\t')) value.erase(0, 1);
                return value;
            };
            for (unsigned variant = 1; variant <= 255; ++variant) {
                const unsigned number = (unsigned(id) << 16) + 0x6a00 + variant;
                try {
                    if (files.messageBank(number) != "message/CharaRR.bmg") break;
                } catch (const std::out_of_range&) {
                    break;
                }
                const auto name = message(number), credit = message(number + 0x1000);
                std::string image;
                if (!modDir.empty()) {
                    const auto stem = std::string(native::driver::driverStem(id)) + "-" + std::to_string(variant);
                    const auto file = modDir / "Character/Portrait" / (stem + "-css.tpl");
                    if (std::filesystem::is_regular_file(file)) {
                        image = "driver/portrait/" + stem;
                        portraits.emplace(image, decodeTpl(readFile(file)));
                    }
                }
                costumes[i].push_back({NamePlate(retro, font, files, path, name, credit), std::move(image)});
                ++counts[id];
            }
        }
    }
};

DriverMenu::DriverMenu(bool retro, const Font& normal, const MenuResources& files, std::u16string_view miiName,
                       const std::filesystem::path& modDir)
    : DriverMenu(port::driver::Roster(retro), normal, files, miiName, modDir) {}

DriverMenu::DriverMenu(const port::driver::Roster& roster, const Font& normal, const MenuResources& files,
                       std::u16string_view miiName, const std::filesystem::path& modDir)
    : data(std::make_shared<Data>(roster, normal, files, miiName, modDir)) {}

const port::driver::CostumeCounts& DriverMenu::counts() const { return data->counts; }

const Textures& DriverMenu::portraits() const { return data->portraits; }

void DriverMenu::State::advance(const PageFrame& f, const Data& d) {
    if (f.tick == tick) return;
    if (!f.tick || f.tick != tick + 1) {
        buttons = {};
        if (tick == ~0u) order = d.order;
        auto& b = buttons[f.focus];
        b.hover = {Hover::State::selected, float((f.tick + 1) % 92)};
        b.scroll = f.tick % 199;
    } else {
        for (int i = 0; i < d.count; ++i) {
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
    // Select from the previous order. Releasing controls remain raised until
    // the shrink animation completes, even when a second selection overlaps.
    auto raised = [&](int i) { return buttons[i].hover.state != Hover::State::free; };
    const auto end = order.begin() + d.count;
    for (auto i = order.begin(); i != end; ++i) {
        auto next = std::min_element(i, end, [&](int l, int r) { return raised(l) < raised(r); });
        std::iter_swap(i, next);
    }
    tick = f.tick;
}

void DriverMenu::draw(DrawList& dst, const PageFrame& f, const std::function<void()>& navigation,
                      const port::driver::CostumeChoices& choices) const {
    const auto& d = *data;
    if (d.roster.driver(f.focus) < 0) throw std::out_of_range("Invalid driver selection");
    state.advance(f, d);
    const float offset = slide(f, 0, d.lastDelay);
    drawPanel(dst, d.preview, offset);
    if (navigation) navigation();
    auto variant = [&](int visual) {
        const int id = d.roster.driver(visual);
        return id >= 0 && id < int(choices.size()) && choices[id] < d.counts[id] ? choices[id] : 0u;
    };
    for (int i = 0; i < d.count; ++i) {
        const int visual = state.order[i];
        const auto& panel = d.buttons[visual];
        const auto choice = variant(visual);
        const auto* costume = choice ? &d.costumes[visual].at(choice) : nullptr;
        const auto& p = panel.position;
        const auto& b = state.buttons[visual];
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
        const float t = b.hover.frame;
        const float scale = anim->scale.at(t);
        const float x = (d.grid.x + p.x + slide(f, p.delay, d.lastDelay)) * root;
        const float y = (d.grid.y + p.y) * root;
        const float sx = p.sx * root * scale, sy = p.sy * root * scale;
        const float shift = (.5f + d.scroll.shift.at(b.scroll)) - .5f;
        const bool focus = f.focus == visual;
        const int click = focus && !f.backward ? f.sinceClick + 1 : 0;
        for (const auto& part : panel.parts) {
            auto& q = dst.emplace_back(part.quad);
            if (part.portrait && costume && !costume->portrait.empty()) q.image = costume->portrait;
            float scaleX = 1, scaleY = 1;
            switch (part.kind) {
                case Part::base: {
                    q.low = q.high = focus ? Color{200, 200, 200, 240} : white;
                    auto color = focus ? accent(d.roster.retro) : Color{20, 20, 20, 128};
                    if (focus) color[3] = 48;
                    for (auto& v : q.vertices) v.tint = color;
                    break;
                }
                case Part::rim:
                    for (auto& v : q.vertices) v.u += shift;
                    break;
                case Part::shade:
                case Part::portraitShade: {
                    const auto& curve = part.kind == Part::shade ? anim->shade : anim->portraitShade;
                    const int alpha = opacity(curve.at(t));
                    for (auto& v : q.vertices) v.tint[3] = alpha;
                    break;
                }
                case Part::press:
                    if (click > 0) {
                        scaleX = d.press.x.at(click);
                        scaleY = d.press.y.at(click);
                        const int alpha = opacity(d.press.alpha.at(click));
                        for (auto& v : q.vertices) v.tint[3] = alpha;
                    }
                    break;
                case Part::hover:
                    if (b.flash > 0) {
                        const float half = .5f * d.hover.x.at(b.flash);
                        const float height = d.hover.y.at(b.flash);
                        const int alpha = opacity(d.hover.alpha.at(b.flash));
                        for (auto& v : q.vertices) {
                            v.x = v.x < 0 ? -half : half;
                            v.y = v.y > 0 ? height : 0;
                            v.tint[3] = alpha;
                        }
                    }
                    break;
                case Part::background:
                    break;
            }
            project(q, part, x, y, sx, sy, scaleX, scaleY);
        }
    }
    d.costumes[f.focus].at(variant(f.focus)).label.draw(dst, offset);
}
}  // namespace native::menu
