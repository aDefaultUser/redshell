#include "layout_control.hpp"

#include <cmath>

namespace native::menu {
namespace {

namespace lyt = race::layout;
using lyt::Layout;
using lyt::Pane;
using Rect = Emitter::Rect;

constexpr float rootY = 1.000000119f;

Rect rect(const Pane& p) {
    const float w = p.size[0], h = p.size[1];
    const float left = -0.5f * float(p.origin % 3) * w, top = 0.5f * float(p.origin / 3) * h;
    return {left, top, left + w, top - h};
}

// The button frame panes show only outside the face, which hides them where
// the two overlap, so their face area is cut out. The panes are unscaled siblings.
constexpr std::array<std::string_view, 3> framePanes{"shadow", "fuchi_black", "fuchi_pattern"};

Wrap wrap(unsigned mode) { return mode == 1 ? Wrap::repeat : mode == 2 ? Wrap::mirror : Wrap::clamp; }

}  // namespace

void Control::animate(Layout& state, std::string_view group, std::string_view name, float frame) const {
    const auto found = animations.find(std::string(group) + "/" + std::string(name));
    if (found == animations.end()) throw std::out_of_range("Missing layout control animation " + std::string(name));
    lyt::apply(found->second, frame, state);
}

void Control::placeAt(Layout& state, float x, float y) const {
    auto& anchor = state.panes.at(state.panes.front().children.at(0));
    anchor.translate = {x, y, placement.position[2]};
    anchor.scale = {anchor.scale[0] * placement.scale[0], anchor.scale[1] * placement.scale[1]};
}

// Affine layout transform: x' = a x + b y + x, y' = c x + d y + y.
struct Emitter::Affine {
    float a{1}, b{}, c{}, d{1}, x{}, y{};
    Affine operator*(const Affine& q) const {
        return {a * q.a + b * q.c, a * q.b + b * q.d, c * q.a + d * q.c, c * q.b + d * q.d,
                a * q.x + b * q.y + x, c * q.x + d * q.y + y};
    }
    static Affine local(const Pane& pane, float width) {
        const float sx = pane.scale[0] * width;
        const auto [sine, cosine] = lyt::sinCos(pane.rotate[2]);
        return {cosine * sx, -sine * pane.scale[1], sine * sx, cosine * pane.scale[1], pane.translate[0],
                pane.translate[1]};
    }
};

Vertex Emitter::project(const Affine& m, float px, float py) const {
    Vertex v;
    const float x = m.a * px + m.b * py + m.x, y = m.c * px + m.d * py + m.y;
    v.x = ((x * rootWidth) * (1.f / 304) * 304.f + 304.f) * (2.f / 640) - 1;
    v.y = ((y * rootY) * (1.f / 228) * -228.f + 228.f) * (2.f / 528) - 1;
    return v;
}

void Emitter::layout(const Layout& state, const std::string& folder) {
    prefix = folder;
    face.reset();
    if (const int base = state.find("color_base"); base >= 0) {
        const auto& p = state.panes[base];
        const auto r = rect(p);
        face = Rect{r[0] + p.translate[0], r[1] + p.translate[1], r[2] + p.translate[0], r[3] + p.translate[1]};
    }
    pane(state, 0, Affine{}, 1.f, false, 0);
}

void Emitter::pane(const Layout& state, int index, const Affine& parent, float parentAlpha, bool influenced,
                   float z) {
    const auto& p = state.panes[index];
    if (!p.visible()) return;
    const Affine global = parent * Affine::local(p, p.flags & 4 ? adjust : 1.f);
    const auto alpha = std::uint8_t(influenced ? p.alpha * parentAlpha : p.alpha);
    z += p.translate[2];
    if (p.kind == Pane::Kind::picture) picture(state, p, global, alpha, z * depth);
    if (p.kind == Pane::Kind::text) text(state, p, global, alpha, z * depth);
    const bool passAlpha = p.influencedAlpha() && p.alpha != 255;
    const float childAlpha = passAlpha ? parentAlpha * p.alpha * (1.f / 255.f) : parentAlpha;
    for (int child : p.children) pane(state, child, global, childAlpha, influenced || passAlpha, z);
}

void Emitter::picture(const Layout& state, const Pane& p, const Affine& m, std::uint8_t alpha, float layer) {
    const auto& material = state.materials.at(p.material);
    Quad q;
    q.layer = layer;
    const auto image = images.find(p.name);
    q.image = image != images.end() ? image->second : prefix + material.texture;
    q.low = material.registers[0];
    q.high = material.registers[1];
    q.wrapU = wrap(material.wrapS);
    q.wrapV = wrap(material.wrapT);
    const auto whole = rect(p);
    const auto [l, t, r, b] = whole;
    // Bilinear UV and color at a point of the pane, from layout corners TL TR BL BR.
    auto vertex = [&](float x, float y) {
        const float s = (x - l) / (r - l), u = (t - y) / (t - b);
        Vertex v = project(m, x, y);
        auto mix = [&](float a, float b2, float c, float d) {
            return std::lerp(std::lerp(a, b2, s), std::lerp(c, d, s), u);
        };
        v.u = mix(p.uv[0][0], p.uv[1][0], p.uv[2][0], p.uv[3][0]);
        v.v = mix(p.uv[0][1], p.uv[1][1], p.uv[2][1], p.uv[3][1]);
        for (int k = 0; k < 4; ++k)
            v.tint[k] = int(std::lround(mix(float(p.colors[0][k]), float(p.colors[1][k]), float(p.colors[2][k]),
                                            float(p.colors[3][k]))));
        v.tint[3] = v.tint[3] * alpha / 255;
        return v;
    };
    auto emit = [&](Rect area) {
        if (area[0] >= area[2] || area[3] >= area[1]) return;
        q.vertices = {vertex(area[0], area[1]), vertex(area[2], area[1]), vertex(area[2], area[3]),
                      vertex(area[0], area[3])};
        out.push_back(q);
    };
    if (!face || std::find(framePanes.begin(), framePanes.end(), p.name) == framePanes.end()) return emit(whole);
    const Rect hole{(*face)[0] - p.translate[0], (*face)[1] - p.translate[1], (*face)[2] - p.translate[0],
                    (*face)[3] - p.translate[1]};
    emit({l, t, r, std::max(b, hole[1])});
    emit({l, std::min(t, hole[3]), r, b});
    emit({l, std::min(t, hole[1]), std::max(l, std::min(r, hole[0])), std::max(b, hole[3])});
    emit({std::min(r, std::max(l, hole[2])), std::min(t, hole[1]), r, std::max(b, hole[3])});
}

void Emitter::text(const Layout& state, const Pane& p, const Affine& m, std::uint8_t alpha, float layer) {
    if (p.text.empty()) return;
    // Layouts that name the race digit font still draw their captions with the menu font.
    const std::string name = "kart_kanji_font.brfnt";
    const auto& material = state.materials.at(p.material);
    const float sx = p.fontSize[0] / float(font.width), sy = p.fontSize[1] / float(font.height);
    std::vector<std::u16string_view> lines;
    std::u16string_view rest = p.text;
    for (;;) {
        const auto end = rest.find(u'\n');
        lines.push_back(rest.substr(0, end));
        if (end == rest.npos) break;
        rest.remove_prefix(end + 1);
    }
    auto width = [&](std::u16string_view line) {
        float w = 0;
        for (std::size_t i = 0; i < line.size(); ++i)
            w += float(font.lookup(line[i]).advance) * sx + (i + 1 < line.size() ? p.charSpace : 0.f);
        return w;
    };
    float block = 0;
    for (auto line : lines) block = std::max(block, width(line));
    const auto [left, top, right, bottom] = rect(p);
    // Long names shrink horizontally to the text box.
    const float fit = block > right - left && block > 0 ? (right - left) / block : 1.f;
    const float lineHeight = float(font.lineFeed) * sy + p.lineSpace;
    const float height = float(lines.size() - 1) * lineHeight + float(font.height) * sy;
    const int hx = p.textOrigin % 3, vy = p.textOrigin / 3;
    const float x0 = left + (right - left - block * fit) * 0.5f * float(hx);
    float y = top - (top - bottom - height) * 0.5f * float(vy);
    Color multiply = p.top;
    multiply[3] = multiply[3] * alpha / 255;
    for (auto line : lines) {
        const int align = p.align ? p.align - 1 : hx;
        float cursor = x0 + (block - width(line)) * fit * 0.5f * float(align);
        for (char16_t c : line) {
            const auto& g = font.lookup(c);
            const auto& sheet = font.sheets.at(g.sheet);
            const float gt = y - float(font.ascent - font.baseline) * sy;
            const float gl = cursor + float(g.left) * sx * fit, gr = gl + float(g.width) * sx * fit;
            const float gb = gt - float(font.cellHeight) * sy;
            Quad q;
            q.image = "font/" + name + "#" + std::to_string(g.sheet);
            q.paint = Paint::glyph;
            q.layer = layer;
            q.low = material.registers[0];
            q.high = material.registers[1];
            q.multiply = multiply;
            const float u0 = float(g.x - 1) / float(sheet.width), v0 = float(g.y - 1) / float(sheet.height);
            const float u1 = u0 + float(g.width) / float(sheet.width);
            const float v1 = v0 + float(font.cellHeight) / float(sheet.height);
            q.vertices = {project(m, gl, gt), project(m, gr, gt), project(m, gr, gb), project(m, gl, gb)};
            q.vertices[0].u = q.vertices[3].u = u0;
            q.vertices[1].u = q.vertices[2].u = u1;
            q.vertices[0].v = q.vertices[1].v = v0;
            q.vertices[2].v = q.vertices[3].v = v1;
            out.push_back(std::move(q));
            cursor += (float(g.advance) * sx + p.charSpace) * fit;
        }
        y -= lineHeight;
    }
}

}  // namespace native::menu
