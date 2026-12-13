#include "menu_panels.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <string_view>

#include "prompt/fonts/message.hpp"

namespace native::menu {
namespace {
constexpr float rootScale = 1.000000119f;
constexpr float panelY = rootScale * .9f;
constexpr float panelX = panelY * (608.f / 832.f);
constexpr float insetY = panelY * .9f;
constexpr float insetX = panelX * .9f;

struct Pane {
    float scaleX, scaleY, x, y;
};

// In the original layout, the captions on the colored rim share a parent
// scaled to 90 percent. The glass overlay is its sibling, not its child.
constexpr Pane inset(float x, float y) { return {insetX, insetY, x * insetX, y * insetY}; }
constexpr Pane glass(float x, float y, float scale = 1) {
    return {panelX * scale, panelY * scale, x * panelX, y * panelY};
}

void image(std::vector<PanelPart>& list, std::string_view name, Pane pane, float width, float height, Color low = clear,
           Color high = white, Color first = white, Color second = white) {
    Quad& q = list.emplace_back(Quad{}, pane.x, pane.y).quad;
    q.image = std::string("button/timg/").append(name) + ".tpl";
    q.low = low;
    q.high = high;
    const float hx = width * .5f * pane.scaleX;
    const float hy = height * .5f * pane.scaleY;
    q.vertices = {{{-hx, hy, 0, 0, first}, {hx, hy, 1, 0, second}, {hx, -hy, 1, 1, first}, {-hx, -hy, 0, 1, second}}};
}

float fixed(float value) { return std::trunc(value * 64.f) / 64.f; }

void caption(std::vector<PanelPart>& list, const Font& font, std::u16string_view text, Pane pane, float bound,
             float width, Color low, Color high, int alpha, float height = 40.8f) {
    float units = 0;
    for (char16_t ch : text) units += font.lookup(ch).advance;
    const float scale = std::min(width / font.width, bound / std::max(units, 1.f));
    float advance = 0;
    for (char16_t ch : text) advance = std::fma(float(font.lookup(ch).advance), scale, advance);
    float cursor = -.5f * advance;
    const float half = fixed(height * .5f) * pane.scaleY;
    for (char16_t ch : text) {
        const auto& g = font.lookup(ch);
        const auto& sheet = font.sheets.at(g.sheet);
        const float start = std::fma(float(g.left), scale, cursor);
        const float left = fixed(start) * pane.scaleX;
        const float right = fixed(std::fma(float(g.width), scale, start)) * pane.scaleX;
        const float u0 = float(g.x - 1) / sheet.width, v0 = float(g.y - 1) / sheet.height;
        const float u1 = float(g.x - 1 + g.width) / sheet.width, v1 = float(g.y - 1 + font.cellHeight) / sheet.height;
        Quad& q = list.emplace_back(Quad{}, pane.x, pane.y).quad;
        q.image = "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet);
        q.paint = Paint::glyph;
        q.low = low;
        q.high = high;
        q.multiply[3] = alpha;
        q.vertices = {{{left, half, u0, v0}, {right, half, u1, v0}, {right, -half, u1, v1}, {left, -half, u0, v1}}};
        cursor = std::fma(float(g.advance), scale, cursor);
    }
}

std::vector<PanelPart> makeFrame(const Font& font, std::u16string_view text) {
    std::vector<PanelPart> draws;
    draws.reserve(6 + text.size() * 4);
    constexpr Color cyan{0, 255, 255, 255};
    constexpr Color blue{0, 0, 255, 255};
    constexpr Color hidden{255, 255, 255, 0};
    constexpr auto rim = "tt_title_button_common_00";
    image(draws, rim, inset(0, 0), 345, 233, clear, cyan, white, blue);
    image(draws, rim, inset(0, 0), 332, 224, {0, 255, 255, 0}, cyan, white, blue);
    image(draws, "tt_top_menu_waku_3", inset(1, 0), 277, 172);
    image(draws, rim, inset(0, 0), 320, 210, hidden, white, hidden, hidden);
    caption(draws, font, text, inset(0, 53), 230, 34.4f, clear, {0, 0, 0, 255}, 255);
    caption(draws, font, text, inset(0, 57), 230, 34.399998f, clear, white, 128);
    caption(draws, font, text, inset(0, 58), 230, 34.4f, {215, 255, 215, 0}, white, 0);
    image(draws, "tt_top_menu_waku_base", glass(.333396912f, 2), 278, 174, clear, white, {0, 255, 255, 128},
          {0, 0, 255, 128});
    image(draws, "tt_top_menu_waku_capsule", glass(.333396912f, -1, 1.1f), 278, 174, clear, white, {255, 255, 255, 128},
          {255, 255, 255, 128});
    caption(draws, font, text, glass(-.66658783f, 57), 245, 34.399998f, clear, {210, 255, 255, 255}, 255);
    return draws;
}

// BRCTR and BRLYT offsets are relative to the table containing each field.
// All views here borrow bytes from MenuResources while the panel is built.
struct Block {
    std::span<const std::uint8_t> bytes;

    Block at(std::size_t offset, std::size_t length = std::dynamic_extent) const {
        if (offset > bytes.size() || (length != std::dynamic_extent && length > bytes.size() - offset))
            throw std::runtime_error("Truncated menu layout");
        return {bytes.subspan(offset, length)};
    }
    unsigned byte(std::size_t offset) const { return at(offset, 1).bytes[0]; }
    unsigned half(std::size_t offset) const { return (byte(offset) << 8) | byte(offset + 1); }
    unsigned word(std::size_t offset) const { return (half(offset) << 16) | half(offset + 2); }
    float number(std::size_t offset) const {
        auto x = std::bit_cast<float>(word(offset));
        if (!std::isfinite(x) || std::abs(x) > 16384) throw std::runtime_error("Invalid panel coordinate");
        return x;
    }
    std::string_view name() const {
        const auto end = std::find(bytes.begin(), bytes.end(), 0);
        if (end == bytes.end()) throw std::runtime_error("Unterminated menu resource name");
        return {reinterpret_cast<const char*>(bytes.data()), std::size_t(end - bytes.begin())};
    }
    Color color(std::size_t offset) const {
        Color c{};
        for (int& v : c) {
            v = std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(half(offset)));
            offset += 2;
        }
        return c;
    }
    Block indexed(unsigned index) const {
        if (index >= half(8)) throw std::runtime_error("Unknown panel material");
        return at(word(12 + 4 * index));
    }
    template <class Visitor>
    void sections(unsigned signature, Visitor visit) const {
        if (word(0) != signature || half(4) != 0xfeff || word(8) != bytes.size())
            throw std::runtime_error("Unknown panel format");
        std::size_t p = half(12);
        for (unsigned i = 0; i < half(14); ++i) {
            const auto size = word(p + 4);
            if (size < 8) throw std::runtime_error("Invalid panel section");
            visit(at(p, size));
            p += size;
        }
    }
};

struct RestPose {
    Color low{}, high{};
    // The Free animation assigns a constant material override to the center
    // caption. Its neighboring highlight layers come from the layout itself.
    explicit RestPose(Block animation) {
        unsigned channels = 0;
        animation.sections(0x524c414e, [&](Block part) {
            if (part.word(0) != 0x70616931) return;
            for (unsigned i = 0; i < part.half(14); ++i) {
                const auto target = part.at(part.word(std::size_t(part.word(16)) + 4 * i));
                if (target.at(0, 20).name() != "text" || target.byte(21) != 1) continue;
                for (unsigned j = 0; j < target.byte(20); ++j) {
                    const auto record = target.at(target.word(24 + 4 * j));
                    if (record.word(0) != 0x524c4d43) continue;
                    for (unsigned k = 0; k < record.byte(4); ++k) {
                        const auto curve = record.at(record.word(8 + 4 * k));
                        const unsigned channel = curve.byte(1);
                        if (channel < 4 || channel >= 12) continue;
                        if (curve.byte(2) != 2 || curve.half(4) != 1) throw std::runtime_error("Animated panel label");
                        auto value = curve.at(curve.word(8)).number(4);
                        (channel < 8 ? low : high)[channel % 4] = std::lround(value);
                        channels |= 1u << (channel - 4);
                    }
                }
            }
        });
        if (channels != 255) throw std::runtime_error("Incomplete panel label colors");
    }
};

std::vector<PanelPart> readLayout(const MenuResources& resources, const Font& font, std::u16string_view text,
                                  const std::string& layout, float sx, float sy) {
    const RestPose rest(Block{resources.at("button/anim/" + layout + "_free.brlan")});
    const Block model{resources.at("button/blyt/" + layout + ".brlyt")};
    std::vector<PanelPart> result;
    std::vector<Pane> stack{{sx * rootScale, sy * rootScale, 0, 0}};
    Pane current = stack.front();
    Block textures, materials;
    model.sections(0x524c5954, [&](Block part) {
        const unsigned type = part.word(0);
        if (type == 0x74786c31) {
            textures = part;
            return;
        }  // txl1
        if (type == 0x6d617431) {
            materials = part;
            return;
        }  // mat1
        if (type == 0x70617331) {
            stack.push_back(current);
            return;
        }  // pas1
        if (type == 0x70616531) {  // pae1
            if (stack.size() == 1) throw std::runtime_error("Unbalanced panel hierarchy");
            stack.pop_back();
            return;
        }
        const bool picture = type == 0x70696331, label = type == 0x74787431;
        if (!picture && !label && type != 0x70616e31) return;
        const auto& parent = stack.back();
        const auto flags = part.byte(8);
        const float correction = flags & 4 ? 608.f / 832.f : 1.f;
        current = {parent.scaleX * correction * part.number(60), parent.scaleY * part.number(64),
                   std::fma(part.number(36), parent.scaleX, parent.x),
                   std::fma(part.number(40), parent.scaleY, parent.y)};
        if (!(flags & 1) || (!picture && !label)) return;
        const auto material = materials.indexed(part.half(picture ? 92 : 80));
        Color low = material.color(20), high = material.color(28);
        if (label) {
            if (material.at(0, 20).name() == "text") {
                low = rest.low;
                high = rest.high;
            }
            caption(result, font, text, current, part.number(68), part.number(100), low, high, part.byte(10),
                    part.number(104));
            return;
        }
        const unsigned id = material.half(64);
        if (id >= textures.half(8) || part.byte(94) != 1) throw std::runtime_error("Unknown panel image");
        const auto file = textures.at(12).at(textures.word(12 + 8 * id)).name();
        if (!file.ends_with(".tpl")) throw std::runtime_error("Unsupported panel image");
        image(result, file.substr(0, file.size() - 4), current, part.number(68), part.number(72), low, high);
        auto& quad = result.back().quad;
        for (unsigned i = 0; i < 4; ++i) {
            auto& v = quad.vertices[i];
            const unsigned corner = i < 2 ? i : 5 - i;
            for (unsigned k = 0; k < 4; ++k) v.tint[k] = part.byte(76 + corner * 4 + k);
            v.tint[3] = v.tint[3] * part.byte(10) / 255;
            v.u = part.number(96 + corner * 8);
            v.v = part.number(100 + corner * 8);
        }
    });
    if (stack.size() != 1 || result.empty()) throw std::runtime_error("Incomplete top menu layout");
    return result;
}

float offset(const PageFrame& frame, bool lower) {
    const int delay = lower ? 2 : 0;
    if (frame.sinceLeave >= 0) {
        const int step = frame.backward ? frame.sinceLeave - (2 - delay) : frame.sinceLeave + 1 - delay;
        return (frame.backward ? 608.f : -608.f) * (.1f * std::clamp(step, 0, 10));
    }
    const int hold = frame.enteringBackward ? 4 - delay : 1 + delay;
    const int step = static_cast<int>(std::min(frame.tick, 16u)) - hold;
    return (frame.enteringBackward ? -608.f : 608.f) * (1.f - .1f * std::clamp(step, 0, 10));
}

}  // namespace

TopPanels::TopPanels(bool retro, const Font& font, std::span<const std::uint8_t> messages)
    : isRetro(retro), buttons(retro, font, messages) {
    const std::u16string_view english[] = {u"Single Player", u"Multiplayer", retro ? u"Retro WFC" : u"Nintendo WFC",
                                           u"Mario Kart Channel"};
    for (unsigned panel = 0; panel < (retro ? 3u : 4u); ++panel) {
        auto& f = frames[panel];
        f.x = retro && panel == 2 ? 0.f : (panel & 1 ? 135.f : -135.f);
        f.y = panel < 2 ? 85.f : -77.f;
        f.layer = panel < 2 ? -.5f : -.45f;
        f.parts =
            messages.empty() ? makeFrame(font, english[panel]) : makeFrame(font, readMessage(messages, 0x7db + panel));
    }
}

TopPanels::TopPanels(bool retro, const Font& font, const MenuResources& resources)
    : isRetro(retro), buttons(retro, font, resources.at("message/Menu.bmg")) {
    constexpr const char* names[] = {"Single", "Multi", "Wifi", "Channel"};
    for (unsigned panel = 0; panel < (retro ? 3u : 4u); ++panel) {
        const Block control{resources.at(std::string("button/ctrl/TopMenu") + names[panel] + "Waku.brctr")};
        if (control.word(0) != 0x62637472 || control.word(4) != 0x00020001)
            throw std::runtime_error("Invalid top menu control");
        const std::string layout(control.at(control.half(16)).at(1).name());
        const auto variants = control.at(control.half(14));
        if (variants.half(2) != 1 || variants.half(6) != 1) throw std::runtime_error("Unknown panel variant");
        const auto wide = variants.at(variants.half(0)).at(32, 20);
        const auto id = variants.at(variants.half(4)).word(4);
        const auto caption = readMessage(resources.at("message/Menu.bmg"), id);
        auto& f = frames[panel];
        f.x = retro && panel == 2 ? 0.f : wide.number(0);
        f.y = wide.number(4);
        f.layer = wide.number(8) / 20.f;
        f.parts = readLayout(resources, font, caption, layout, wide.number(12), wide.number(16));
    }
}

void TopPanels::draw(DrawList& draws, const PageFrame& frame, unsigned panel) const {
    if (panel >= (isRetro ? 3u : 4u)) throw std::out_of_range("Unknown top menu panel");
    const auto& f = frames[panel];
    const float tx = (f.x + offset(frame, panel >= 2)) * rootScale;
    const float ty = f.y * rootScale;
    for (const auto& sprite : f.parts) {
        Quad& q = draws.emplace_back(sprite.quad);
        q.layer = f.layer;
        q.cutout = q.image != "button/timg/tt_top_menu_waku_3.tpl";
        for (auto& v : q.vertices) {
            v.x = ((v.x + (sprite.x + tx)) * (1.f / 304) * 304.f + 304.f) * (2.f / 640) - 1;
            v.y = ((v.y + (sprite.y + ty)) * (1.f / 228) * -228.f + 228.f) * (2.f / 528) - 1;
        }
    }
    buttons.draw(draws, frame, panel);
}

}  // namespace native::menu
