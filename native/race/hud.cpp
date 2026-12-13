#include "hud.hpp"

#include "archive.hpp"
#include "course_assets.hpp"
#include "driver_model.hpp"
#include "engine_class.hpp"
#include "hud_item.hpp"
#include "hud_layout.hpp"
#include "hud_map.hpp"
#include "hud_renderer.hpp"
#include "item_presentation.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"
#include "prompt/fonts/message.hpp"
#include "race_frame.hpp"
#include "race_timing.hpp"
#include "route.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>

namespace native::race {
namespace {

using layout::Layout;
using layout::Pane;
using Path = std::filesystem::path;
using Timing = port::cup::RaceTiming;

// The layout root scales widescreen units to the 608-pixel display. Its
// measured coefficients differ by one float step from 608/832 and 1.
constexpr float rootX = 0.7307692766f, rootY = 1.000000119f;

// Display ticks of the countdown text, relative to the grid. Each number
// replaces the previous one after a second; GO! plays its full fade.
constexpr unsigned countFirst = Timing::raceStart - 189, countSpacing = 60, countLength = 70;
// The top controls drop in and the bottom ones rise in once the countdown phase begins.
constexpr unsigned slideTicks = 20;
constexpr float slideDistance = 360.18f;
// First player colors: the time and lap gradient in layout corner order
// (top left, top right, bottom left, bottom right) and the map searchlight.
// Retro Rewind draws them light gray, slightly translucent.
struct Theme {
    std::array<menu::Color, 4> gradient;
    menu::Color light;
};
constexpr Theme palTheme{{{{232, 212, 0, 255}, {232, 212, 0, 255}, {255, 255, 40, 255}, {255, 255, 80, 255}}},
                         {232, 212, 0, 255}};
constexpr Theme retroTheme{{{{255, 255, 255, 253}, {255, 255, 255, 253}, {235, 235, 235, 253}, {235, 235, 235, 253}}},
                           {230, 230, 230, 255}};
// The Retro Rewind music caption shows from the start for this many ticks.
constexpr unsigned captionTicks = 199, captionFade = 20;
// Place changes spin the number closed over the whole close animation, then
// open it for ten frames; the last open frame already looks like the rest pose.
constexpr unsigned closeFrames = 16, openFrames = 10;
// The displayed race time trails the race clock by two frames. Its
// millisecond digit in the recordings also varies with the host clock.
constexpr unsigned timerLag = 2;
// Layout position of a battle rank, under the time.
constexpr std::array<float, 2> battleRankAt{255, 120};
constexpr float frameMilliseconds = 1000.f / 59.94f;

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}

// Layout transform: x' = a x + b y + e z + x, y' = c x + d y + f z + y, z' = g x + h y + k z + z.
// The depth terms only matter below panes turned about X.
struct Affine {
    float a{1}, b{}, c{}, d{1}, x{}, y{};
    float e{}, f{}, g{}, h{}, k{1}, z{};
    Affine operator*(const Affine& q) const {
        return {a * q.a + b * q.c + e * q.g,     a * q.b + b * q.d + e * q.h,     c * q.a + d * q.c + f * q.g,
                c * q.b + d * q.d + f * q.h,     a * q.x + b * q.y + e * q.z + x, c * q.x + d * q.y + f * q.z + y,
                a * q.e + b * q.f + e * q.k,     c * q.e + d * q.f + f * q.k,     g * q.a + h * q.c + k * q.g,
                g * q.b + h * q.d + k * q.h,     g * q.e + h * q.f + k * q.k,     g * q.x + h * q.y + k * q.z + z};
    }
    std::array<float, 2> apply(float px, float py) const { return {a * px + b * py + x, c * px + d * py + y}; }
};

Affine local(const Pane& pane) {
    const auto [sine, cosine] = layout::sinCos(pane.rotate[2]);
    Affine m{cosine * pane.scale[0], -sine * pane.scale[1], sine * pane.scale[0], cosine * pane.scale[1],
             pane.translate[0], pane.translate[1]};
    m.z = pane.translate[2];
    if (pane.rotate[0] != 0) {
        // The X turn applies before the Z turn, as in the layout's XYZ rotation matrix.
        const auto [sx, cx] = layout::sinCos(pane.rotate[0]);
        m.b = -sine * cx * pane.scale[1], m.d = cosine * cx * pane.scale[1];
        m.e = sine * sx, m.f = -cosine * sx;
        m.h = sx * pane.scale[1], m.k = cx;
    }
    return m;
}

menu::Vertex project(const Affine& m, float px, float py) {
    const auto [x, y] = m.apply(px, py);
    menu::Vertex v;
    v.x = ((x * rootX) * (1.f / 304) * 304.f + 304.f) * (2.f / 640) - 1;
    v.y = ((y * rootY) * (1.f / 228) * -228.f + 228.f) * (2.f / 528) - 1;
    return v;
}

std::uint8_t inherit(std::uint8_t alpha, float parent) { return std::uint8_t(alpha * parent); }

struct Resources {
    std::map<std::string, Bytes, std::less<>> files;
    std::map<std::string, Font, std::less<>> fonts;

    void mount(const Path& archive) {
        for (auto& [name, bytes] : loadArchive(archive)) {
            auto path = std::string_view(name);
            if (path.starts_with("./")) path.remove_prefix(2);
            files.insert_or_assign(lower(path), std::move(bytes));
        }
    }
    const Bytes& at(std::string_view name) const {
        const auto found = files.find(lower(name));
        if (found == files.end()) throw std::out_of_range("Missing race HUD resource " + std::string(name));
        return found->second;
    }
};

// A layout control: placement from its .brctr variant, pristine layout and animations.
struct Control {
    layout::Placement placement;
    Layout base;
    std::map<std::string, layout::Animation> animations;

    Control(const Resources& files, std::string_view control, std::string_view variant,
            std::string_view folder = "game_image") {
        const std::string root(folder);
        placement = layout::readControl(files.at(root + "/ctrl/" + std::string(control) + ".brctr"), variant);
        base = layout::readLayout(files.at(root + "/blyt/" + placement.layout + ".brlyt"));
        for (const auto& group : placement.groups)
            for (const auto& [name, file] : group.animations)
                animations.try_emplace(name, layout::readAnimation(files.at(root + "/anim/" + file)));
    }
    const layout::Animation& animation(std::string_view name) const {
        const auto found = animations.find(std::string(name));
        if (found == animations.end()) throw std::out_of_range("Missing HUD animation " + std::string(name));
        return found->second;
    }
    // The first child of the root takes the control position in place of its
    // own translation. Its scale multiplies the pane's, including animated scales.
    void place(Layout& state, float offsetY = 0) const {
        auto& anchor = state.panes.at(state.panes.front().children.at(0));
        anchor.translate = {placement.position[0], placement.position[1] + offsetY, placement.position[2]};
        anchor.scale = {anchor.scale[0] * placement.scale[0], anchor.scale[1] * placement.scale[1]};
    }
    Layout placed(float offsetY = 0) const {
        Layout state = base;
        place(state, offsetY);
        return state;
    }
};

class Emitter {
public:
    Emitter(const Resources& files, std::vector<menu::Quad>& out) : files(files), out(out) {}

    void layout(const Layout& lyt, std::string_view folder = "game_image/timg/") {
        prefix = folder;
        pane(lyt, 0, Affine{}, 1.f, false);
    }

    // Per-pane picture overrides: vertex colors, alpha and register colors.
    std::map<std::string, std::array<menu::Color, 4>, std::less<>> colors;
    std::map<std::string, std::string, std::less<>> images;
    std::map<std::string, menu::Color, std::less<>> textColors;

private:
    const Resources& files;
    std::vector<menu::Quad>& out;
    std::string prefix;

    void pane(const Layout& lyt, int index, const Affine& parent, float parentAlpha, bool influenced) {
        const auto& p = lyt.panes[index];
        if (!p.visible()) return;
        const Affine global = parent * local(p);
        const std::uint8_t alpha = influenced ? inherit(p.alpha, parentAlpha) : p.alpha;
        if (p.kind == Pane::Kind::picture) picture(lyt, p, global, alpha);
        if (p.kind == Pane::Kind::text) text(lyt, p, global, alpha);
        const bool passAlpha = p.influencedAlpha() && p.alpha != 255;
        const float childAlpha = passAlpha ? parentAlpha * p.alpha * (1.f / 255.f) : parentAlpha;
        for (int child : p.children) pane(lyt, child, global, childAlpha, influenced || passAlpha);
    }

    static std::array<float, 4> rect(const Pane& p) {
        const float w = p.size[0], h = p.size[1];
        const float left = -0.5f * float(p.origin % 3) * w, top = 0.5f * float(p.origin / 3) * h;
        return {left, top, left + w, top - h};
    }

    void picture(const Layout& lyt, const Pane& p, const Affine& m, std::uint8_t alpha) {
        const auto& material = lyt.materials.at(p.material);
        menu::Quad q;
        const auto image = images.find(p.name);
        q.image = image != images.end() ? image->second : prefix + material.texture;
        q.low = material.registers[0];
        q.high = material.registers[1];
        q.wrapU = material.wrapS == 1 ? menu::Wrap::repeat : material.wrapS == 2 ? menu::Wrap::mirror : menu::Wrap::clamp;
        q.wrapV = material.wrapT == 1 ? menu::Wrap::repeat : material.wrapT == 2 ? menu::Wrap::mirror : menu::Wrap::clamp;
        const auto [l, t, r, b] = rect(p);
        const auto tint = colors.find(p.name);
        constexpr int corners[4]{0, 1, 3, 2};  // Draw order TL TR BR BL from layout order TL TR BL BR
        for (int i = 0; i < 4; ++i) {
            const int c = corners[i];
            auto& v = q.vertices[i];
            v = project(m, c % 2 ? r : l, c / 2 ? b : t);
            v.u = p.uv[c][0];
            v.v = p.uv[c][1];
            v.tint = tint != colors.end() ? tint->second[c] : p.colors[c];
            v.tint[3] = v.tint[3] * alpha / 255;
        }
        out.push_back(std::move(q));
    }

    // Message controls in pane text: group 0 type 0 scales the following
    // glyphs by a percentage and type 1 selects a color; others are skipped.
    // A line feed advances by the line height at the current scale.
    void text(const Layout& lyt, const Pane& p, const Affine& m, std::uint8_t alpha) {
        if (p.text.empty() || lyt.fonts.empty()) return;
        const auto& name = lyt.fonts.front();
        const auto& font = files.fonts.at(name);
        const auto& material = lyt.materials.at(p.material);
        const float sx = p.fontSize[0] / float(font.width), sy = p.fontSize[1] / float(font.height);
        struct Line {
            std::u16string_view text;
            float scale{1}, width{};  // Scale at the line's first glyph.
        };
        std::vector<Line> lines;
        float scale = 1;
        auto control = [](std::u16string_view s, std::size_t i) {
            return s[i] == 0x1a && i + 1 < s.size() ? std::min<std::size_t>(s[i + 1] >> 9, s.size() - i) : 0;
        };
        auto scaleOf = [&](std::u16string_view s, std::size_t i, float current) {
            if (control(s, i) >= 4 && (s[i + 1] & 0xff) == 0 && s[i + 2] == 0) return float(s[i + 3]) / 100.f;
            return current;
        };
        for (std::u16string_view rest = p.text;;) {
            const auto end = rest.find(u'\n');
            Line line{rest.substr(0, end)};
            for (std::size_t i = 0; i < line.text.size() && control(line.text, i); i += control(line.text, i))
                scale = scaleOf(line.text, i, scale);
            line.scale = scale;
            std::vector<float> advances;
            for (std::size_t i = 0; i < line.text.size();) {
                if (const auto n = control(line.text, i)) {
                    scale = scaleOf(line.text, i, scale);
                    i += n;
                    continue;
                }
                advances.push_back(float(font.lookup(line.text[i++]).advance) * sx * scale);
            }
            for (std::size_t i = 0; i < advances.size(); ++i)
                line.width += advances[i] + (i + 1 < advances.size() ? p.charSpace : 0.f);
            lines.push_back(line);
            if (end == rest.npos) break;
            rest.remove_prefix(end + 1);
        }
        float block = 0, height = 0;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            block = std::max(block, lines[i].width);
            height += i + 1 < lines.size() ? float(font.lineFeed) * sy * lines[i].scale + p.lineSpace
                                           : float(font.height) * sy * lines[i].scale;
        }
        const auto [left, top, right, bottom] = rect(p);
        const int hx = p.textOrigin % 3, vy = p.textOrigin / 3;
        const float x0 = left + (right - left - block) * 0.5f * float(hx);
        float y = top - (top - bottom - height) * 0.5f * float(vy);
        const auto color = textColors.find(p.name);
        menu::Color multiply = color != textColors.end() ? color->second : p.top;
        multiply[3] = multiply[3] * alpha / 255;
        menu::Color high = material.registers[1];
        for (const auto& line : lines) {
            const int align = p.align ? p.align - 1 : hx;
            float cursor = x0 + (block - line.width) * 0.5f * float(align);
            scale = line.scale;
            for (std::size_t i = 0; i < line.text.size();) {
                if (const auto n = control(line.text, i)) {
                    scale = scaleOf(line.text, i, scale);
                    if (n >= 4 && (line.text[i + 1] & 0xff) == 0 && line.text[i + 2] == 1)
                        high = textInk(line.text[i + 3], material.registers[1]);
                    i += n;
                    continue;
                }
                const auto& g = font.lookup(line.text[i++]);
                const auto& sheet = font.sheets.at(g.sheet);
                const float gx = sx * scale, gy = sy * scale;
                // Glyph cells hang from the line top by the ascent above the cell baseline.
                const float gt = y - float(font.ascent - font.baseline) * gy;
                const float gl = cursor + float(g.left) * gx, gr = gl + float(g.width) * gx;
                const float gb = gt - float(font.cellHeight) * gy;
                menu::Quad q;
                q.image = "font/" + name + "#" + std::to_string(g.sheet);
                q.paint = menu::Paint::glyph;
                q.low = material.registers[0];
                q.high = high;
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
                cursor += float(g.advance) * gx + p.charSpace;
            }
            y -= float(font.lineFeed) * sy * scale + p.lineSpace;
        }
    }

    // Message color codes, as the menus draw them.
    static menu::Color textInk(unsigned code, menu::Color fallback) {
        switch (code) {
            case 2: return {255, 255, 255, 255};
            case 0x10:
            case 0x30: return {255, 255, 0, 255};
            case 0x12: return {255, 182, 0, 255};
            case 0x13: return {255, 145, 0, 255};
            case 0x15: return {255, 73, 0, 255};
            case 0x17: return {255, 0, 0, 255};
            case 0x20: return {255, 70, 70, 255};
            case 0x21: return {100, 180, 255, 255};
            case 0x31: return {0, 111, 255, 255};
            case 0x33: return {0, 186, 0, 255};
            case 0x40: return {234, 117, 125, 255};
            default: return fallback;
        }
    }
};

// Append the parts of an axis-aligned quad that lie outside another one.
void outside(const menu::Quad& q, const menu::Quad& hole, std::vector<menu::Quad>& out) {
    auto bounds = [](const menu::Quad& r) {
        std::array<float, 4> b{r.vertices[0].x, r.vertices[0].y, r.vertices[0].x, r.vertices[0].y};
        for (const auto& v : r.vertices) b = {std::min(b[0], v.x), std::min(b[1], v.y), std::max(b[2], v.x), std::max(b[3], v.y)};
        return b;
    };
    const auto [x0, y0, x1, y1] = bounds(q);
    const auto h = bounds(hole);
    const float hx0 = std::clamp(h[0], x0, x1), hx1 = std::clamp(h[2], x0, x1);
    const float hy0 = std::clamp(h[1], y0, y1), hy1 = std::clamp(h[3], y0, y1);
    // Texture coordinates are affine in an axis-aligned quad.
    const auto& a = q.vertices[0];
    auto uv = [&](float x, float y) {
        const auto& c = q.vertices[2];
        const float s = (x - a.x) / (c.x - a.x), t = (y - a.y) / (c.y - a.y);
        return std::array<float, 2>{a.u + s * (c.u - a.u), a.v + t * (c.v - a.v)};
    };
    auto piece = [&](float l, float b, float r, float t) {
        if (!(r > l && t > b)) return;
        menu::Quad p = q;
        // Keep the source winding: move each corner to the edge it lies on.
        for (auto& v : p.vertices) {
            v.x = v.x == x0 ? l : r;
            v.y = v.y == y0 ? b : t;
            const auto c = uv(v.x, v.y);
            v.u = c[0];
            v.v = c[1];
        }
        out.push_back(std::move(p));
    };
    piece(x0, y0, x1, hy0);    // Below the hole in clip space
    piece(x0, hy1, x1, y1);    // Above it
    piece(x0, hy0, hx0, hy1);  // Left
    piece(hx1, hy0, x1, hy1);  // Right
}

// Vertical slide of a corner control after the given number of slide-in steps, as a fraction
// of the distance.
float slideAt(unsigned step) {
    const float p = float(step) * 0.05f;
    const float rest = (1 - p) * (1 - p) * (10.f / 9);
    return p < 0.7f ? rest - 1.f / 9 : -rest;
}

// The four corner controls slide in once the countdown phase begins.
float slide(unsigned gridTick) {
    return slideAt(std::min(gridTick > Timing::countdownStart ? gridTick - Timing::countdownStart : 0u, slideTicks));
}

std::array<unsigned, 7> timeDigits(unsigned ms) {
    unsigned minutes = ms / 60000, seconds = ms / 1000 % 60, milli = ms % 1000;
    if (minutes > 99) minutes = 99, seconds = 59, milli = 999;
    return {minutes / 10, minutes % 10, seconds / 10, seconds % 10, milli / 100, milli / 10 % 10, milli % 10};
}

// The Retro Rewind course pack that holds the selected cup, with the cup's
// index within that pack. Packs embed their messages after the PULS header.
struct CoursePack {
    Bytes data;
    unsigned localCup{};

    CoursePack(const Path& mod, const course::CourseAssets& assets) {
        const auto regular = readFile(mod / "Binaries/ConfigRT.pul");
        const bool custom = assets.archive.starts_with("CT/");
        data = custom ? readFile(mod / "Binaries/ConfigCT.pul") : regular;
        // Custom cups count from the first cup after the regular pack.
        localCup = assets.cup;
        if (custom) {
            auto half = [&](std::size_t at) { return unsigned(regular.at(at)) << 8 | regular.at(at + 1); };
            auto word = [&](std::size_t at) { return unsigned(half(at)) << 16 | half(at + 2); };
            localCup -= half(word(12) + 12);
        }
    }
    std::u16string message(std::uint32_t id) const {
        auto word = [&](std::size_t at) {
            if (at + 4 > data.size()) throw std::runtime_error("Truncated course pack");
            return std::uint32_t(data[at]) << 24 | std::uint32_t(data[at + 1]) << 16 |
                   std::uint32_t(data[at + 2]) << 8 | data[at + 3];
        };
        const auto offset = word(16);
        return readMessage(std::span<const std::uint8_t>(data).subspan(offset, word(offset + 8)), id);
    }
};

std::u16string musicCaption(const Path& mod, const course::CourseAssets& assets) {
    const CoursePack pack(mod, assets);
    const unsigned index = pack.localCup * 4 + assets.race;
    const std::uint32_t id = assets.variant ? 0x620000 + 16 * index + assets.variant : 0x170000 + index;
    try {
        return u"\nMusic: " + pack.message(id);
    } catch (const std::exception&) {
        return {};
    }
}

// Replace message argument controls (group 2 type 0x11) with the given texts.
std::u16string substitute(std::u16string_view pattern, std::initializer_list<std::u16string_view> arguments) {
    std::u16string text;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == 0x1a && i + 3 < pattern.size() && pattern[i + 1] == 0x802 && pattern[i + 2] == 0x11) {
            if (pattern[i + 3] < arguments.size()) text += arguments.begin()[pattern[i + 3]];
            i += 3;
        } else {
            text += pattern[i];
        }
    }
    return text;
}

// The Grand Prix heading and course name shown over the course flyover.
struct FlyoverTitles {
    std::optional<Control> cup, course;
    std::u16string heading, name;
    std::string icon;  // Empty when the edition shows no cup icon.

    FlyoverTitles(const Resources& files, const Path& filesDir, const Path& mod, const course::CourseAssets& assets,
                  const Selection& selection) {
        const bool retro = !mod.empty();
        // Retro Rewind flies over with the layouts of its race archive, a
        // 580-unit course name pane. Its replaced assets hold a narrower one.
        Resources own;
        if (retro) own.mount(mod / "UI/Race.szs");
        const auto& demo = retro ? own : files;
        cup.emplace(demo, "cup_name", "cup_name", "demo");
        course.emplace(demo, "course_name", "course_name", "demo");
        // Message text draws with the message font, as in the menus. The
        // layouts name the timer font, which has no lowercase letters.
        for (auto* control : {&*cup, &*course}) control->base.fonts = {"kart_kanji_font.brfnt"};
        if (selection.battle != Battle::none) {
            // A battle stage flies over with its name alone, without a cup or class heading.
            name = assets.label;
            return;
        }
        // Retro Rewind's headings come from its own race messages, which list
        // 500cc, 200cc, 150cc and 100cc and drop the hyphen before the race.
        Bytes retroRace;
        if (retro) retroRace = loadArchive(mod / "Assets/RaceAssets.szs").at("message/Race.bmg");
        const auto& race = retro ? retroRace : files.at("message/race.bmg");
        // The heading names the live engine mode: Retro Rewind's 100cc races show 200cc.
        const unsigned speed = retro ? engineClass(selection, true, 1).engine
                                     : selection.mirror ? 3 : std::min(selection.engineClass, 2u);
        std::u16string cupName;
        if (retro) {
            const CoursePack pack(mod, assets);
            cupName = pack.message(0x10000 + pack.localCup);
            // The mod composes the name and its authors' line in code. The
            // recorded draws show them at 120% and 96% of the pane's font size.
            // Group 0 type 0 controls set the glyph scale in percent.
            auto size = [](char16_t percent) { return std::u16string{0x1a, 0x800, 0, percent}; };
            name = size(120) + assets.label;
            try {
                const auto authors = pack.message(0x30000 + pack.localCup * 4 + assets.race);
                if (!authors.empty()) name += u'\n' + size(96) + authors;
            } catch (const std::exception&) {
                // A course without credits shows its name alone.
            }
        } else {
            const auto menu = loadArchive(filesDir / "Scene/UI/MenuSingle_E.szs");
            cupName = readMessage(menu.at("message/Common.bmg"), 0x23f0 + assets.cup);
            name = assets.label;
            constexpr const char* icons[] = {"kinoko", "flower", "star", "oukan", "koura", "banana", "konoha", "thunder"};
            if (assets.cup < std::size(icons)) icon = std::string("demo/timg/tt_cup_icon_") + icons[assets.cup] + "_00.tpl";
        }
        if (selection.seriesRaces) {
            const auto text = "Race " + std::to_string(selection.round + 1) + " of " + std::to_string(selection.seriesRaces);
            heading.assign(text.begin(), text.end());
        } else {
            heading = substitute(readMessage(race, 0x582 + std::min(selection.race, 3u)),
                                 {readMessage(race, 0x589 + speed), cupName});
        }
    }

    void emit(Emitter& out) const {
        if (!heading.empty()) {
            auto title = cup->placed();
            title.pane("cup_name").text = heading;
            auto& picture = title.pane("cup_icon");
            if (icon.empty())
                picture.flags &= ~1;
            else
                out.images["cup_icon"] = icon;
            out.layout(title, "demo/timg/");
            out.images.clear();
        }
        auto label = course->placed();
        for (const auto* pane : {"shadow", "course_name"}) label.pane(pane).text = name;
        out.layout(label, "demo/timg/");
    }
};

}  // namespace

struct Hud::Impl {
    bool retro{};
    Path mod;
    bool mirror{};
    // Time Trials show no place.
    bool trial{};
    // Battles show the time left, the player's score and either the red and blue totals or the
    // player's rank, without laps (battle OBSERVATIONS.md, f3100 of both -end runs).
    bool battle{}, teams{};
    std::optional<Control> teamScore, points;
    Resources files;
    HudRenderer renderer;
    HudMap map;
    MapFrame mapFrame;
    Control time, lap, position, count, mapControl, startLine, chara;
    Control itemWindow;
    Layout itemPictures;  // Item icons by picture name
    std::optional<std::string> megaCloudPicture;  // Replaces the cloud's icon when present
    std::optional<Control> caption;
    std::u16string captionText;
    std::optional<FlyoverTitles> titles;
    std::array<std::u16string, 4> countText;
    std::optional<StartPoint> start;
    std::vector<menu::Quad> quads;

    // Place indicator: the shown number and its close or open animation,
    // for the most recent updates by simulation tick.
    enum class Turn { idle, closing, opening };
    struct Rank {
        unsigned tick{};
        Turn phase{Turn::idle};
        unsigned shown{12}, frame{};
    };
    std::array<Rank, 4> ranks{};
    unsigned updates{};

    // The item window, kept like the place animation for the most recent updates.
    struct Window {
        unsigned tick{};
        ItemWindow state;
    };
    std::array<Window, 4> windows{};
    unsigned windowUpdates{};

    void updateWindow(const RaceFrame& frame) {
        Window next = windowUpdates ? windows[(windowUpdates - 1) % windows.size()] : Window{};
        if (windowUpdates && next.tick == frame.status.tick) return;
        next.tick = frame.status.tick;
        next.state.update(frame.items.racers.front(), frame.status.gridTick > Timing::countdownStart);
        windows[windowUpdates++ % windows.size()] = next;
    }

    ItemWindow windowAt(unsigned tick) const {
        const Window* best = nullptr;
        for (unsigned i = 0; i < std::min(windowUpdates, unsigned(windows.size())); ++i)
            if (windows[i].tick <= tick && (!best || windows[i].tick > best->tick)) best = &windows[i];
        return best ? best->state : ItemWindow{};
    }

    // The player's score in its team's number font, and the red and blue totals: red reads right
    // to left from the dash, blue left to right, each without leading zeros. Each pane's digit
    // pattern picks its own color's digit at frames 0 to 9.
    void battleScores(Emitter& emit, const RaceFrame& frame, float fall) const {
        const auto& own = frame.battle.racers.front();
        {
            auto lyt = points->placed(-slideDistance * points->placement.scale[1] * fall);
            if (own.team == 2) lyt.fonts.front() = "mario_font_number_blue.brfnt";
            for (auto& pane : lyt.panes)
                if (pane.kind == Pane::Kind::text) {
                    const auto text = std::to_string(std::max(0, own.score));
                    pane.text.assign(text.begin(), text.end());
                }
            emit.layout(lyt);
        }
        if (!teamScore) return;
        auto lyt = teamScore->placed(slideDistance * teamScore->placement.scale[1] * fall);
        for (const bool red : {true, false}) {
            const auto digits = std::to_string(std::clamp(frame.battle.teamPoints[red ? 0 : 1], 0, 999));
            static constexpr const char* names[2][3]{{"blue_a", "blue_b", "blue_c"}, {"red_c", "red_b", "red_a"}};
            for (unsigned k = 0; k < 3; ++k) {
                const char* name = names[red][k];
                auto& pane = lyt.pane(name);
                if (k >= digits.size()) {
                    pane.flags &= ~1;
                    continue;
                }
                // Red fills from the dash leftward with the last digit first.
                const char digit = red ? digits[digits.size() - 1 - k] : digits[k];
                Layout pattern = teamScore->base;
                layout::apply(teamScore->animation(std::string("texture_") + name), float(digit - '0'), pattern);
                for (auto& m : lyt.materials)
                    if (m.name == name)
                        for (const auto& t : pattern.materials)
                            if (t.name == name) m.texture = t.texture;
            }
        }
        emit.layout(lyt);
    }

    std::string itemImage(Item item, int count) const {
        if (item == Item::thunderCloud && megaCloudPicture) return *megaCloudPicture;
        const auto& picture = itemPictures.pane(itemPicture(item, count));
        return "game_image/timg/" + itemPictures.materials.at(picture.material).texture;
    }

    Rank rankAt(unsigned tick) const {
        Rank best{};
        bool found = false;
        for (unsigned i = 0; i < std::min(updates, unsigned(ranks.size())); ++i) {
            const auto& r = ranks[i];
            if (r.tick <= tick && (!found || r.tick > best.tick)) best = r, found = true;
        }
        return best;
    }

    Impl(const Path& filesDir, const Path& mod, const course::CourseAssets& assets, const Selection& selection)
        : retro(!mod.empty()), mod(mod), mirror(selection.mirror && mod.empty()), trial(selection.trial != Trial::none),
          files(load(filesDir, mod)), map(assets, mirror),
          mapFrame(map.frame()), time(files, "time_number", "CtrlRaceTime_1"), lap(files, "lap_number", "CtrlRaceLap_1_0"),
          position(files, "position", "CtrlRaceRankNum_1_0"), count(files, "count", "CountGO_1_0"),
          mapControl(files, "map", "map_1"), startLine(files, "map_start_line", "start_line"),
          chara(files, "map_chara", "map_chara"), itemWindow(files, "item_window_new", "CtrlRaceItemWindow_1_0"),
          itemPictures(layout::readLayout(files.at("game_image/blyt/item.brlyt"))) {
        battle = selection.battle != Battle::none;
        teams = battle && selection.teams;
        if (megaCloudLook(retro, selection.cloudType))
            if (const auto found = files.files.find(lower(megaCloudLayout)); found != files.files.end())
                if (auto image = megaCloudImage(found->second); image && files.files.contains(lower(*image)))
                    megaCloudPicture = std::move(image);
        if (battle) points.emplace(files, "point", "CtrlRacePoint_1_0");
        if (teams) teamScore.emplace(files, "battle_total_point", "total_point_1");
        const auto& race = files.at("message/Race.bmg");
        for (unsigned i = 0; i < countText.size(); ++i) countText[i] = readMessage(race, 0x4b1 + i);
        const auto fonts = loadArchive(retro ? mod / "UI/Font.szs" : filesDir / "Scene/UI/Font.szs");
        for (const auto* name : {"tt_kart_font_rodan_ntlg_pro_b.brfnt", "kart_kanji_font.brfnt",
                                 "mario_font_number_red.brfnt", "mario_font_number_blue.brfnt"}) {
            const auto found = fonts.find(name);
            if (found == fonts.end()) throw std::runtime_error("Missing race font " + std::string(name));
            files.fonts.emplace(name, readFont(found->second));
        }
        // Battle stages have no start line, and their music is the stage slot's, without a caption.
        if (const auto route = readRoute(assets.kmp()); !route.starts.empty() && !battle) start = route.starts.front();
        if (retro && !battle) {
            captionText = musicCaption(mod, assets);
            if (!captionText.empty()) caption.emplace(files, "CTInfo", "CTInfo");
        }
        if (map.available()) renderer.setExternal("map", map.texture(), !retro);
        // Time Trials have no flyover, so they never show these titles.
        if (!trial) {
            try {
                titles.emplace(files, filesDir, mod, assets, selection);
            } catch (const std::exception&) {
                // A course pack without these messages flies over without titles.
            }
        }
    }

    // Load the images of the emitted quads, then draw them.
    void present() {
        for (const auto& q : quads) {
            if (renderer.hasImage(q.image)) continue;
            if (q.image.starts_with("font/")) {
                const auto hash = q.image.find('#');
                const auto& font = files.fonts.at(q.image.substr(5, hash - 5));
                renderer.setImage(q.image, font.sheets.at(std::stoul(q.image.substr(hash + 1))));
            } else if (q.image.starts_with("file:")) {
                renderer.setImage(q.image, decodeTpl(readFile(q.image.substr(5))));
            } else {
                renderer.setImage(q.image, decodeTpl(files.at(q.image)));
            }
        }
        renderer.draw(quads);
    }

    static Resources load(const Path& filesDir, const Path& mod) {
        Resources r;
        if (mod.empty()) {
            r.mount(filesDir / "Scene/UI/Race.szs");
            r.mount(filesDir / "Scene/UI/Race_E.szs");
        } else {
            // Later mounts take priority. As for the mod's menus, replaced
            // assets win over the disc's English race archive, then the mod's.
            r.mount(mod / "Assets/RaceAssets.szs");
            r.mount(mod / "UI/Race.szs");
            r.mount(filesDir / "Scene/UI/Race_E.szs");
            r.mount(mod / "Assets/ReplacedAssets.szs");
        }
        return r;
    }

    // Retro Rewind skins have their own map icons beside the driver models.
    // Mii faces are rendered from save data, which the HUD does not read.
    std::optional<std::string> icon(const rider::GridEntry& entry) const {
        if (retro && entry.variant) {
            const auto skin = mod / "Character/Map" /
                              (std::string(driver::driverStem(entry.driverId)) + "-" + std::to_string(entry.variant) + ".tpl");
            if (std::filesystem::is_regular_file(skin)) return "file:" + skin.string();
        }
        // Both editions spell Funky Kong's small icon st_fuky_32x32, unlike his portraits.
        static constexpr const char* names[] = {
            "mario", "baby_peach", "waluigi", "koopa", "baby_daisy", "karon", "baby_mario", "luigi",
            "kinopio", "donky", "yoshi", "wario", "baby_luigi", "kinopico", "noko", "daisy",
            "peach", "catherine", "didy", "teresa", "koopa_jr", "hone_koopa", "fuky", "roseta"};
        if (entry.driverId >= std::size(names)) return std::nullopt;
        return std::string("game_image/timg/st_") + names[entry.driverId] + "_32x32.tpl";
    }
};

Hud::Hud(const Path& files, const Path& mod, const course::CourseAssets& assets, const Selection& selection)
    : impl(std::make_unique<Impl>(files, mod, assets, selection)) {}

Hud::~Hud() = default;

const std::vector<menu::Quad>& Hud::quads() const { return impl->quads; }

void Hud::update(const RaceFrame& frame) {
    auto& d = *impl;
    d.updateWindow(frame);
    using Step = Impl::Turn;
    const unsigned place = std::clamp(frame.status.place, 1u, 12u);
    Impl::Rank next = d.updates ? d.ranks[(d.updates - 1) % d.ranks.size()] : Impl::Rank{};
    if (d.updates && next.tick == frame.status.tick) return;  // One update per tick
    next.tick = frame.status.tick;
    switch (next.phase) {
        case Step::idle:
            if (place != next.shown && frame.status.phase >= Phase::racing) {
                next.phase = Step::closing;
                next.frame = 0;
            }
            break;
        case Step::closing:
            if (++next.frame == closeFrames) {
                next.phase = Step::opening;
                next.frame = 0;
            }
            break;
        case Step::opening:
            // The new number shows from the second open frame.
            if (next.frame == 0) next.shown = place;
            if (++next.frame == openFrames) {
                next.phase = Step::idle;
                next.shown = place;
            }
            break;
    }
    d.ranks[d.updates++ % d.ranks.size()] = next;
}

void Hud::draw(const RaceFrame& frame) {
    auto& d = *impl;
    d.quads.clear();
    if (frame.status.phase == Phase::flyover) {
        // The Grand Prix titles stay up through the flyover, under its fades.
        if (d.titles) {
            Emitter emit(d.files, d.quads);
            d.titles->emit(emit);
            d.present();
        }
        return;
    }
    const unsigned g = frame.status.gridTick;
    const float fall = slide(g);
    Emitter emit(d.files, d.quads);

    // Minimap, start line and racer markers.
    if (d.map.available()) {
        const auto& placement = d.mapControl.placement;
        const float offset = -slideDistance * placement.scale[1] * fall;
        auto map = d.mapControl.placed(offset);
        const auto& anchor = map.panes.at(map.panes.front().children.at(0));
        const Affine frameToLayout = local(anchor);
        emit.images["race_null"] = "map";
        emit.colors["race_null"] = {menu::Color{255, 255, 255, 100}, {255, 255, 255, 100}, {255, 255, 255, 100},
                                    {255, 255, 255, 100}};
        auto onlyMap = map;
        for (int child : onlyMap.panes[onlyMap.find("race_null")].children) onlyMap.panes[child].flags &= ~1;
        emit.layout(onlyMap);
        emit.images.clear();
        emit.colors.clear();
        const float half = 110.f;  // Half the map pane, in map units.
        auto place = [&](float x, float z) {
            const auto uv = d.mapFrame.uv(x, z);
            return frameToLayout.apply((uv[0] - 0.5f) * 2 * half, (0.5f - uv[1]) * 2 * half);
        };

        if (d.start) {
            auto line = d.startLine.placed();
            auto& lineAnchor = line.panes.at(line.panes.front().children.at(0));
            const auto at = place(d.start->position.x, d.start->position.z);
            lineAnchor.translate = {at[0], at[1], 0};
            lineAnchor.scale = placement.scale;
            lineAnchor.rotate[2] = d.mirror ? d.start->rotation.y : -d.start->rotation.y;
            emit.layout(line);
        }

        auto markers = d.chara.placed();
        const int root = markers.panes.front().children.at(0);
        auto& panes = markers.panes;
        // Rivals from last place to first, then the player on top.
        std::array<unsigned, std::tuple_size_v<decltype(frame.racers)>> order{};
        const unsigned count = std::min<unsigned>(frame.racerCount, order.size());
        for (unsigned i = 0; i < count; ++i) order[i] = (i + 1) % count;
        std::stable_sort(order.begin(), order.begin() + count - 1,
                         [&](unsigned a, unsigned b) { return frame.racers[a].place > frame.racers[b].place; });
        for (const unsigned index : std::span(order).first(count)) {
            const auto& racer = frame.racers[index];
            const bool player = index == 0;
            auto& anchor = panes[root];
            const auto p = place(racer.state.position[0], racer.state.position[2]);
            anchor.translate = {p[0], p[1], 0};
            anchor.scale = placement.scale;
            auto& icon = markers.pane("chara_0_0");
            icon.scale = {player ? 0.8f : 0.6f, player ? 0.8f : 0.6f};
            for (auto* name : {"chara_shadow_0_0", "chara_shadow_0_1"}) {
                auto& shadow = markers.pane(name);
                shadow.scale = {0.85f, 0.85f};
                shadow.flags = std::uint8_t(player ? shadow.flags | 1 : shadow.flags & ~1);
            }
            auto& light = markers.pane("light");
            light.scale = {0.8f, 0.8f};
            light.flags = std::uint8_t(player ? light.flags | 1 : light.flags & ~1);
            // The player's light points along the kart's travel direction.
            const auto& dir = racer.state.direction;
            const float heading = std::atan2(d.mirror ? -dir[0] : dir[0], -dir[2]) * (180.f / std::numbers::pi_v<float>);
            light.rotate[2] = -heading;
            for (const auto* name : {"text_line_0_n", "text_line_1_n", "text_line_2_n", "text_line_3_n"})
                markers.pane(name).flags &= ~1;
            for (auto& m : markers.materials) {
                if (m.name == "light") {
                    const auto& light = d.retro ? retroTheme.light : palTheme.light;
                    m.registers[0] = {light[0], light[1], light[2], 0};
                    m.registers[1] = light;
                }
            }
            const auto image = d.icon(racer.entry);
            auto& face = markers.pane("chara_0_n");
            face.flags = std::uint8_t(image ? face.flags | 1 : face.flags & ~1);
            if (image) emit.images = {{"chara_0_0", *image}, {"chara_shadow_0_0", *image}, {"chara_shadow_0_1", *image}};
            const menu::Color tint{255, 255, 255, player ? 255 : 160};
            emit.colors["chara_0_0"] = {tint, tint, tint, tint};
            const menu::Color glow{255, 255, 255, 180};
            emit.colors["light"] = {glow, glow, glow, glow};
            emit.layout(markers);
            emit.images.clear();
            emit.colors.clear();
            if (player && image) {
                // The outline draws after the icon but fails the depth test
                // across the icon's whole quad, transparent texels included.
                const std::size_t icon = d.quads.size() - 3;  // Followed by the two outline quads
                std::vector<menu::Quad> outline;
                for (std::size_t i = icon + 1; i < d.quads.size(); ++i) outside(d.quads[i], d.quads[icon], outline);
                d.quads.resize(icon + 1);
                d.quads.insert(d.quads.end(), outline.begin(), outline.end());
            }
        }
    }

    // Lap and time with the player gradient.
    const auto& gradient = (d.retro ? retroTheme : palTheme).gradient;
    if (!d.battle) {
        auto lyt = d.lap.placed(slideDistance * d.lap.placement.scale[1] * fall);
        const auto& pattern = d.lap.animation("texture_pattern_0_9_0");
        Layout current = lyt;
        layout::apply(pattern, float(std::clamp(frame.status.lap, 1u, 8u)), current);
        Layout total = lyt;
        layout::apply(pattern, float(std::min(frame.status.laps, 8u)), total);
        for (auto& m : current.materials)
            if (m.name == "lap_riight")
                for (const auto& t : total.materials)
                    if (t.name == m.name) m.texture = t.texture;
        for (const auto& p : current.panes)
            if (p.kind == Pane::Kind::picture) emit.colors[p.name] = gradient;
        emit.layout(current);
        emit.colors.clear();
    }
    {
        auto lyt = d.time.placed(slideDistance * d.time.placement.scale[1] * fall);
        layout::apply(d.time.animation("normal"), 0, lyt);
        unsigned ms = 0;
        if (d.battle)
            ms = frame.status.remainingMs;
        else if (frame.status.phase == Phase::finish)
            ms = frame.status.elapsedMs;
        else if (frame.status.phase == Phase::racing && frame.status.elapsed > timerLag)
            ms = unsigned(float(frame.status.elapsed - timerLag) * frameMilliseconds);
        const auto digits = timeDigits(ms);
        static constexpr const char* panes[]{"race_null", "time_01", "time_02", "time_03",
                                             "time_04",   "time_05", "time_06"};
        const auto& pattern = d.time.animation("texture_pattern_0_9_0");
        for (unsigned i = 0; i < digits.size(); ++i) {
            Layout digit = d.time.base;
            layout::apply(pattern, float(digits[i]), digit);
            for (auto& m : lyt.materials)
                if (m.name == panes[i])
                    for (const auto& t : digit.materials)
                        if (t.name == m.name) m.texture = t.texture;
        }
        for (const auto& p : lyt.panes)
            if (p.kind == Pane::Kind::picture) emit.colors[p.name] = gradient;
        emit.layout(lyt);
        emit.colors.clear();
    }

    // Item window: the reel turns its two icons a quarter turn about X per step.
    {
        const auto window = d.windowAt(frame.status.tick);
        auto lyt = d.itemWindow.placed(slideDistance * d.itemWindow.placement.scale[1] * slideAt(window.step));
        auto& above = lyt.pane("item_next_null");
        auto& below = lyt.pane("item_curr_null");
        below.rotate[0] = 90;  // Edge on until the first spin
        if (window.reel) {
            const float turn = *window.reel;
            const auto [sine, cosine] = layout::sinCos(90 * turn);
            above.translate = {0, 20 * cosine, 0};
            above.rotate[0] = 90 * (1 - turn);
            below.translate = {0, -20 * sine, 0};
            below.rotate[0] = 90 * turn;
        }
        below.flags = std::uint8_t(window.below ? below.flags | 1 : below.flags & ~1);
        lyt.pane("item_next").scale = window.nextScale;
        for (auto& m : lyt.materials) {
            if (m.name == "item_next" && window.nextLow) m.registers[0] = *window.nextLow;
            if ((m.name == "item_curr" || m.name == "hilight_curr") && window.shade)
                m.registers[1] = {*window.shade, *window.shade, *window.shade, 255};
        }
        if (window.next != Item::none) emit.images["item_next"] = d.itemImage(window.next, window.nextCount);
        if (window.previous != Item::none) emit.images["item_curr"] = d.itemImage(window.previous, -1);
        emit.colors["hilight_next"] = emit.colors["hilight_curr"] = gradient;
        emit.layout(lyt);
        emit.images.clear();
        emit.colors.clear();
    }

    if (d.battle) d.battleScores(emit, frame, fall);

    // Place. Team battles show the team totals instead.
    if (!d.trial && !d.teams) {
        const auto rank = d.rankAt(frame.status.tick);
        Layout lyt = d.position.base;
        layout::apply(d.position.animation("texure_patten_rank"), float(rank.shown - 1), lyt);
        layout::apply(d.position.animation("default"), 0, lyt);
        if (rank.phase == Impl::Turn::closing)
            layout::apply(d.position.animation("eClose"), float(rank.frame), lyt);
        else if (rank.phase == Impl::Turn::opening)
            layout::apply(d.position.animation("eOpen"), float(rank.frame), lyt);
        else
            layout::apply(d.position.animation("eWait"), 0, lyt);
        d.position.place(lyt, -slideDistance * d.position.placement.scale[1] * fall);
        if (d.battle) {
            // A battle without teams shows its rank under the time, where team totals sit
            // (observed Retro frame; the original placement code is not ported).
            auto& anchor = lyt.panes.at(lyt.panes.front().children.at(0));
            anchor.translate[0] = battleRankAt[0];
            anchor.translate[1] = battleRankAt[1] + slideDistance * fall;
        }
        emit.layout(lyt);
    }

    // Retro Rewind music caption, from the start of the race.
    if (d.caption && frame.status.phase >= Phase::racing && g < Timing::raceStart + captionTicks) {
        auto lyt = d.caption->placed();
        auto& text = lyt.pane("TextBox_00");
        text.text = d.captionText;
        text.flags |= 1;
        const unsigned age = g - Timing::raceStart + 1, left = Timing::raceStart + captionTicks - g;
        text.alpha = std::uint8_t(255 * std::min({age, left, captionFade}) / captionFade);
        emit.layout(lyt);
    }

    // Countdown.
    if (g > countFirst) {
        const unsigned step = std::min((g - countFirst - 1) / countSpacing, 3u);
        const unsigned age = g - (countFirst + countSpacing * step);
        if (age <= countLength) {
            auto lyt = d.count.placed();
            layout::apply(d.count.animation("Fadein"), float(age), lyt);
            for (auto* name : {"text_00", "text_01", "text_light"}) lyt.pane(name).text = d.countText[step];
            emit.layout(lyt);
        }
    }

    d.present();
}

}  // namespace native::race
