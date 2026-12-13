#include "top_footer.hpp"
#include "top_logic.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace native::menu {
namespace {

constexpr float rootX = 0.7307692766f;
constexpr float rootY = 1.000000119f;

struct Transform {
    float tx{}, ty{}, sx = rootY, sy = rootY;

    Transform child(float x, float y, float scaleX, float scaleY) const {
        return {tx + x * sx, ty + y * sy, sx * scaleX, sy * scaleY};
    }

    Vertex project(float x, float y, float u, float v, Color tint = white) const {
        const float px = tx + x * sx, py = ty + y * sy;
        return {((px * (1.f / 304) * 304 + 304) * (2.f / 640)) - 1,
                ((py * (1.f / 228) * -228 + 228) * (2.f / 528)) - 1, u, v, tint};
    }
};

using View = std::span<const std::uint8_t>;

std::uint32_t word(View data, std::size_t offset) {
    if (offset > data.size() || data.size() - offset < 4) throw std::runtime_error("Truncated footer layout");
    return (unsigned(data[offset]) << 24) | (unsigned(data[offset + 1]) << 16)
         | (unsigned(data[offset + 2]) << 8) | data[offset + 3];
}

float number(View data, std::size_t offset) {
    const float n = std::bit_cast<float>(word(data, offset));
    if (!std::isfinite(n) || std::abs(n) > 8192) throw std::runtime_error("Invalid footer pane");
    return n;
}

View pane(View file, std::string_view name) {
    if (word(file, 0) != 0x524c5954 || word(file, 8) != file.size()) throw std::runtime_error("Invalid footer layout");
    for (std::size_t offset = word(file, 12) >> 16; offset < file.size();) {
        auto size = word(file, offset + 4);
        if (size < 8 || size > file.size() - offset) throw std::runtime_error("Truncated footer block");
        if ((word(file, offset) == 0x70696331 || word(file, offset) == 0x74787431) && size >= 116) {
            const auto bytes = file.subspan(offset, size);
            const auto* p = reinterpret_cast<const char*>(bytes.data()+12);
            if (std::string_view(p, 16).starts_with(name) && name.size() < 16 && p[name.size()] == 0) return bytes;
        }
        offset += size;
    }
    throw std::runtime_error("Missing footer pane " + std::string(name));
}

Transform transform(View data, Transform parent = {}) {
    const float width = data[8] & 4 ? rootX / rootY : 1.f;
    return parent.child(number(data, 36), number(data, 40), number(data, 60) * width, number(data, 64));
}

Quad picture(View data, std::string image, Transform parent = {}) {
    if (data.size() < 128 || data[9] > 8 || data[94] == 0) throw std::runtime_error("Invalid footer picture");
    Quad q;
    q.image = std::move(image);
    const auto t = transform(data, parent);
    const auto w = number(data, 68), h = number(data, 72);
    const float x = -(data[9] % 3) * .5f * w;
    const float y = (data[9] / 3) * .5f * h;
    constexpr std::array<unsigned,4> order{0,1,3,2};
    for (unsigned i = 0; i < 4; ++i) {
        const auto corner = order[i];
        const auto rgba = data.subspan(76 + corner * 4, 4);
        Color tint{rgba[0], rgba[1], rgba[2], rgba[3]};
        q.vertices[i] = t.project(x + (corner % 2) * w, y - (corner / 2) * h, number(data, 96 + 8 * corner),
                                  number(data, 100 + 8 * corner), tint);
    }
    return q;
}

float fixed(float x) { return std::trunc(x * 64) / 64; }

DrawList label(const Font& font, View text, std::u16string_view message) {
    const auto t = transform(text);
    const float scale = number(text, 100) / font.width;
    const float height = number(text, 104);
    float width = 0;
    for (char16_t c : message) width += font.lookup(c).advance * scale;
    const float available = number(text, 68);
    if (scale <= 0 || available <= 0 || height <= 0) throw std::runtime_error("Invalid footer text dimensions");
    const float fit = width > available ? available / width : 1.f;
    const float origin = -available + std::max(0.f, available - width);
    float cursor = 0;
    DrawList out;
    out.reserve(message.size());
    for (char16_t c : message) {
        const auto& g = font.lookup(c);
        const auto& atlas = font.sheets.at(g.sheet);
        if (atlas.width <= 0 || atlas.height <= 0) throw std::runtime_error("Invalid footer font atlas");
        // The font's bearings are fractions of each measured advance. Fit
        // the entire line before quantizing its two independent glyph edges.
        const float advance = g.advance * scale;
        auto edge = [&](int bearing) {
            const float offset = g.advance > 0 ? advance * bearing / g.advance : 0.f;
            return fixed(origin + fit * (cursor + offset));
        };
        const float x0 = edge(g.left), x1 = edge(g.left + g.width);
        const float y = fixed(height * .5f);
        const float u0 = float(g.x - 1) / atlas.width, u1 = float(g.x - 1 + g.width) / atlas.width;
        const float v0 = float(g.y - 1) / atlas.height, v1 = float(g.y - 1 + font.cellHeight) / atlas.height;
        auto& q = out.emplace_back();
        q.image = "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet);
        q.paint = Paint::glyph;
        q.low = {47,35,71,0};
        q.vertices = {t.project(x0, y, u0, v0), t.project(x1, y, u1, v0),
                      t.project(x1, -y, u1, v1), t.project(x0, -y, u0, v1)};
        cursor += advance;
    }
    return out;
}

int opacity(const PageFrame& frame) {
    int remaining = frame.enteringBackward ? 13 : 10;
    int age = std::max(0, remaining - int(std::min(frame.tick, 13u)));
    if (frame.sinceLeave >= 0) {
        age = std::max(0, std::min(frame.sinceLeave, 12) + (frame.backward ? -1 : 2));
    } else if (!frame.backward && frame.sinceClick == (frame.focus == 4 ? 2 : 33)) {
        age = 1;
    }
    return 255 * std::max(0, 100 - age * age) / 100;
}

}  // namespace

TopFooter::TopFooter(bool retro, const Font& normal, const MenuResources& resources)
    : TopFooter(normal, resources, {0x7e4, 0x7e5, 0x7e6, 0x7e7, 0x7e8, 0x7e9, retro ? 0u : 0x7eau, 0x7eb}) {}

TopFooter::TopFooter(const Font& normal, const MenuResources& resources, const MessageIds& ids) {
    if (normal.width <= 0 || normal.height <= 0) throw std::invalid_argument("Invalid menu font");
    const View data = resources.at("bg/blyt/obi_bottom_message.brlyt");
    const View text = pane(data, "text");
    for (unsigned i = 0; i < labels_.size(); ++i) {
        if (ids[i]) labels_[i] = label(normal, text, resources.message(ids[i]));
    }
    for (std::string_view name : {"text_base", "text_base_00", "text_fuchi", "text_fuchi_00"}) {
        const auto plate = pane(data, name);
        if (!(plate[8] & 1)) continue;
        auto& layer = plates_.emplace_back(picture(plate, "bg/timg/tt_block_16x16.tpl"), plate[10]);
        if (name.starts_with("text_base")) layer.quad.low = {255,255,255,0};
    }
    auto trim = [this](View data, std::string image, Transform parent = {}) {
        if (!(data[8] & 1)) return;
        auto& q = trim_.emplace_back(picture(data, std::move(image), parent));
        q.cutout = q.image != "bg/timg/tt_obi_check_000.tpl";
        for (auto& v : q.vertices) v.tint[3] = v.tint[3] * data[10] / 255;
    };
    const auto left = pane(data, "obi_base_l");
    trim(left, "bg/timg/tt_obi_bottom_left_000.tpl");
    trim(pane(data, "obi_base_r"), "bg/timg/tt_obi_bottom_right_000.tpl", transform(left));
    trim(pane(data, "obi_base_c"), "bg/timg/tt_obi_bottom_curve_000.tpl", transform(left));
    trim(pane(data, "check"), "bg/timg/tt_obi_check_000.tpl");
}

void TopFooter::draw(DrawList& out, const PageFrame& frame, int subButton) const {
    drawCaption(out, port::top::buttonFor(frame.focus, subButton), opacity(frame));
}

void TopFooter::drawCaption(DrawList& out, int button, int alpha) const {
    if (button >= 0 && button < int(labels_.size()) && !labels_[button].empty()) {
        for (const auto& plate : plates_) {
            auto& q = out.emplace_back(plate.quad);
            const int opacity = plate.alpha * alpha / 255;
            for (auto& v : q.vertices) v.tint[3] = opacity * v.tint[3] / 255;
        }
        for (const auto& original : labels_[button]) out.emplace_back(original).multiply[3] = alpha;
    }
    out.insert(out.end(), trim_.begin(), trim_.end());
}

}  // namespace native::menu
