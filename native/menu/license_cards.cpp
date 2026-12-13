#include "license_cards.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "prompt/animation/prompt_animation.hpp"

namespace native::menu {
namespace {

using port::license::Hover;
using prompt::detail::opacity;
using prompt::detail::sample;
struct CardTextures {
    std::string_view pattern, border, edge, cupPrefix;
};

constexpr CardTextures buttonTextures{"button/timg/tt_pattern_chek_bokashi_32x32.tpl",
                                      "button/timg/tt_license_icon_004.tpl", "button/timg/tt_window_vol1.tpl",
                                      "button/timg/tt_cup_icon_lisense_"};
constexpr CardTextures controlTextures{"control/timg/tt_pattern_chek_bokashi_32x32.tpl",
                                       "control/timg/tt_license_icon_004.tpl", "control/timg/tt_window_vol1.tpl",
                                       "control/timg/tt_cup_icon_lisense_"};
constexpr Color black{0, 0, 0, 255};
constexpr Color blue{0, 0, 255, 255};

struct Rect {
    float left, top, right, bottom;
};

struct Transform {
    float x, y, sx, sy;

    Transform child(float dx, float dy, float scaleX = 1, float scaleY = 1) const {
        return {x + dx * sx, y + dy * sy, sx * scaleX, sy * scaleY};
    }

    Vertex vertex(float px, float py, float u, float v, Color tint) const {
        const auto tx = px * sx + x, ty = py * sy + y;
        return {((tx * (1.f / 304)) * 304 + 304) * (2.f / 640) - 1, ((ty * (1.f / 228)) * -228 + 228) * (2.f / 528) - 1,
                u, v, tint};
    }
};

struct Colors {
    Color tl = white, tr = white, br = white, bl = white;
};

Quad& rectangle(DrawList& list, std::string_view image, Transform t, Rect r, Rect uv = {0, 0, 1, 1}, Colors c = {}) {
    auto& q = list.emplace_back();
    q.image = image;
    q.vertices = {t.vertex(r.left, r.top, uv.left, uv.top, c.tl), t.vertex(r.right, r.top, uv.right, uv.top, c.tr),
                  t.vertex(r.right, r.bottom, uv.right, uv.bottom, c.br),
                  t.vertex(r.left, r.bottom, uv.left, uv.bottom, c.bl)};
    return q;
}

Quad& picture(DrawList& list, std::string_view image, Transform t, float w, float h, Rect uv = {0, 0, 1, 1},
              Colors c = {}) {
    return rectangle(list, image, t, {-w * .5f, h * .5f, w * .5f, -h * .5f}, uv, c);
}

void panel(DrawList& list, Transform t, std::string_view edge) {
    constexpr float x = 239.166656f * .5f, y = 151.944427f * .5f;
    constexpr float inset = 8, u = (x * 2 - inset) / inset, v = (y * 2 - inset) / inset;
    auto& fill = rectangle(list, "", t, {-x + inset, y - inset, x - inset, -y + inset}, {0, 0, 0, 0});
    fill.paint = Paint::solid;
    fill.multiply = black;
    rectangle(list, edge, t, {-x, y, x - inset, y - inset}, {0, 0, u, 1}).high = black;
    rectangle(list, edge, t, {x - inset, y, x, -y + inset}, {1, 0, 0, v}).high = black;
    rectangle(list, edge, t, {-x + inset, -y + inset, x, -y}, {u, 1, 0, 0}).high = black;
    rectangle(list, edge, t, {-x, y - inset, -x + inset, -y}, {0, v, 1, 0}).high = black;
}

void medals(DrawList& list, Transform origin, std::string_view pattern) {
    auto add = [&](float x, Color low, Color high) {
        auto& q = picture(list, pattern, origin.child(x, 0), 10, 10);
        q.low = low;
        q.high = high;
    };
    add(-17.7777767f, {127, 69, 0, 0}, {199, 134, 78, 255});
    add(18.8888855f, {111, 111, 111, 0}, {210, 210, 210, 255});
    add(1.11110997f, {107, 107, 0, 0}, {195, 195, 0, 255});
}

void cups(DrawList& list, Transform origin, bool unlocked, std::string_view cupPrefix) {
    struct Cup {
        const char* texture;
        float x, y;
    };
    constexpr Cup icons[] = {{"kinoko", -19.4444695f, 7.36106491f}, {"flower", -2.50003052f, 7.49997425f},
                             {"star", 13.8888474f, 7.49995136f},    {"oukan", 31.111084f, 7.77774429f},
                             {"koura", 48.3333206f, 7.49997616f},   {"banana", 64.9999847f, 7.49997616f},
                             {"kinokor", 81.9444351f, 7.63886929f}, {"thunder", 99.1666412f, 8.05552101f}};
    constexpr Cup locked[] = {{"hatena", 13.8888493f, 7.63888216f},
                              {"hatena", 31.111063f, 7.63888407f},
                              {"hatena", 82.2221375f, 7.63888168f},
                              {"hatena", 99.1665649f, 7.63888025f}};
    auto append = [&](const Cup& icon) {
        picture(list, std::string(cupPrefix) + icon.texture + ".tpl", origin.child(icon.x, icon.y), 14, 14);
    };
    for (unsigned i = 0; i < 8; ++i)
        if (unlocked || i % 4 < 2) append(icons[i]);
    if (!unlocked)
        for (const auto& icon : locked) append(icon);
}

// The text control quantizes both glyph edges separately to 1/64 of a layout unit.
void label(DrawList& list, const Font& font, Transform t, std::u16string_view value, float size, float height,
           Color low, Color high, float maxWidth) {
    const auto fixed = [](float x) { return std::trunc(64 * x) / 64; };
    float scale = size / font.width, width = 0;
    for (char16_t c : value) width += font.lookup(c).advance * scale;
    if (width > maxWidth) {
        scale *= maxWidth / width;
        width = maxWidth;
    }
    const float halfHeight = fixed(height * .5f);
    float cursor = 0;
    for (char16_t c : value) {
        const auto& g = font.lookup(c);
        const float left = cursor - width * .5f + g.left * scale;
        const float right = left + g.width * scale;
        cursor += g.advance * scale;
        if (!g.width) continue;
        const auto& sheet = font.sheets.at(g.sheet);
        auto& q = rectangle(list, "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet), t,
                            {fixed(left), halfHeight, fixed(right), -halfHeight},
                            {float(g.x - 1) / sheet.width, float(g.y - 1) / sheet.height,
                             float(g.x - 1 + g.width) / sheet.width, float(g.y - 1 + font.cellHeight) / sheet.height});
        q.paint = Paint::glyph;
        q.low = low;
        q.high = high;
    }
}

float zoom(Hover hover) {
    switch (hover.state) {
        case Hover::State::selected:
            return 1.15f;
        case Hover::State::selecting:
            return sample(hover.frame, {0, .87f, .0933333263f}, {3, 1.15f, .0933333263f});
        case Hover::State::releasing:
            return sample(hover.frame, {0, 1.15f, -.0559999943f}, {5, .87f, -.0559999943f});
        default:
            return .87f;
    }
}

float scroll(unsigned phase) {
    const float u = sample(phase, {0, 0, .02f}, {300, 6, .02f});
    return (u + .5f) - .5f;
}

float slide(const PageFrame& frame, bool top) {
    if (frame.sinceLeave >= 0) {
        const int delay = top == frame.backward ? 2 : 0;
        float progress = std::clamp(frame.sinceLeave + 1 - delay, 0, 10) * .1f;
        return (frame.backward ? 608.f : -608.f) * progress;
    }
    const int delay = top == frame.enteringBackward ? 3 : 1;
    const int elapsed = std::clamp(int(std::min(frame.tick, 13u)) - delay, 0, 10);
    return (frame.enteringBackward ? -608.f : 608.f) * (1 - elapsed * .1f);
}

void light(DrawList& list, Transform t, int age, bool green, std::string_view border) {
    const int frame = age >= 0 && age < 20 ? age + 1 : 0;
    const auto alpha = opacity(frame <= 3 ? sample(frame, {0, 0, 66.6666641f}, {3, 200, 0})
                                          : sample(frame, {3, 200, 0}, {20, 0, -11.7647057f}));
    const float sx = sample(frame, {0, 1, 0}, {3, green ? 1.05362296f : 1.05f, 0});
    const float sy = sample(frame, {0, 1, 0}, {3, green ? .982522249f : 1.05f, 0});
    auto& q = picture(list, border, t.child(0, 0, sx, sy), 250, 166);
    q.low = green ? Color{179, 255, 179, 0} : Color{255, 255, 255, 0};
    q.high = green ? Color{218, 255, 177, 255} : white;
    for (auto& v : q.vertices) v.tint[3] = alpha;
}
}  // namespace

LicenseCards::LicenseCards(bool retro, const Font& source) : retro(retro), font(source) {
    if (font.width <= 0 || font.sheets.empty()) throw std::invalid_argument("Missing license font");
}

void LicenseCards::setPlayerName(unsigned slot, std::u16string_view name) { names.at(slot) = name; }

std::array<unsigned, 6> LicenseCards::advance(const PageFrame& f) {
    if (f.tick == 0) {
        // Options opens a new section. A dialog instead returns to the existing controls.
        if (!f.enteringBackward || f.focus == 4) order = {0, 1, 2, 3, 4, 5};
        hover = {};
        hover.at(f.focus).state = Hover::State::selected;
        phase.fill(30);
        if (f.focus < 4) phase[f.focus] = 0;
        flash.fill(20);
    } else {
        for (unsigned i = 0; i < hover.size(); ++i) {
            const bool focus = f.focus == int(i);
            const auto before = hover[i].state;
            if (i == 4)
                hover[i].advance(focus, 5.f, 100.f, 92.f);
            else
                hover[i].advance(focus);
            if (i >= 4) continue;
            if (hover[i].state == Hover::State::free)
                phase[i] = 30;
            else if (before != Hover::State::free)
                phase[i] = (phase[i] + 1) % 299;
            if (focus && (before == Hover::State::free || before == Hover::State::releasing))
                flash[i] = 0;
            else if (flash[i] < 20)
                ++flash[i];
        }
    }

    // Each tick sorts the previous draw order. Multiple overlapping releases
    // all share the raised depth and retain the original selection-sort ties.
    auto raised = [&](unsigned i) { return hover[i].state != Hover::State::free; };
    for (auto i = order.begin(); i != order.end(); ++i) {
        const auto lowest =
            std::min_element(i, order.end(), [&](unsigned a, unsigned b) { return raised(a) < raised(b); });
        std::iter_swap(i, lowest);
    }
    return order;
}

void LicenseCards::draw(DrawList& list, const PageFrame& f, unsigned slot, bool populated) const {
    drawCard(list, f, slot, populated, slot < 2 ? Layout::top : Layout::bottom);
}

void LicenseCards::drawCreated(DrawList& list, const PageFrame& f, unsigned slot) const {
    drawCard(list, f, slot, true, Layout::centered);
}

void LicenseCards::drawSettings(DrawList& list, const PageFrame& f, unsigned slot) const {
    drawCard(list, f, slot, true, Layout::settings);
}

void LicenseCards::drawCard(DrawList& list, const PageFrame& f, unsigned slot, bool populated, Layout layout) const {
    if (slot >= 4) throw std::out_of_range("Invalid license slot");
    // Individually rounded pane offsets from the three license layouts.
    struct Offsets {
        float root, border, background, pattern, nameBar, name;
        float rows[4];
        float number, portraitBar, portrait, empty, glow, confirm;
    };
    constexpr Offsets offsets[] = {{111.25f,
                                    -74.1451416f,
                                    -72.4784698f,
                                    -73.0011902f,
                                    -18.7792244f,
                                    -17.9229164f,
                                    {-81.9229279f, -98.5895844f, -115.256256f, -131.922928f},
                                    -43.3085823f,
                                    -37.0340309f,
                                    -65.1451416f,
                                    -36.2562218f,
                                    -74.1451263f,
                                    -74.1776276f},
                                   {-21.f,
                                    72.9812851f,
                                    74.6479492f,
                                    74.1252365f,
                                    128.347198f,
                                    129.203506f,
                                    {65.2034988f, 48.5368385f, 31.8701706f, 15.2034998f},
                                    103.817841f,
                                    110.092392f,
                                    81.9812851f,
                                    110.870201f,
                                    72.9813004f,
                                    72.9487991f},
                                   {42.5f,
                                    -.00721740723f,
                                    1.65944672f,
                                    1.13673401f,
                                    55.358696f,
                                    56.215004f,
                                    {-7.78500366f, -24.451664f, -41.1183319f, -57.7850037f},
                                    30.8293381f,
                                    37.1038895f,
                                    8.99278259f,
                                    37.8816986f,
                                    -.00720214844f,
                                    -.0397033691f}};
    const bool settings = layout == Layout::settings;
    const bool centered = settings || layout == Layout::centered;
    const auto& y = offsets[static_cast<unsigned>(settings ? Layout::centered : layout)];
    const bool top = layout == Layout::top;
    const float scale = centered ? 1.15f : zoom(hover[slot]);
    // The widescreen adjustment is on null_all, below the control's own scale.
    constexpr float root = 1.000000119f;
    Transform base;
    if (centered) {
        const int enterDelay = settings && f.enteringBackward ? 2 : 3;
        const int leaveDelay = settings && f.backward ? 2 : 3;
        const float entered = std::clamp(int(std::min(f.tick, 14u)) - 1 - enterDelay, 0, 10) * .1f;
        const float left = std::clamp(f.sinceLeave + 1 - leaveDelay, 0, 10) * .1f;
        const float displacement = f.sinceLeave < 0 ? (f.enteringBackward ? -608.f : 608.f) * (1 - entered)
                                                    : (f.backward ? 608.f : -608.f) * left;
        base = {((settings ? 130.f : 0.f) + displacement) * root, (settings ? -27.f : -80.f) * root, root, root};
    } else {
        constexpr float control = .95f * root;
        base = {((slot & 1 ? 125.f : -125.f) + slide(f, top)) * root, (top ? 55.f : -125.f) * root, control, control};
    }
    const Transform card = base.child(.333332002f, y.root, scale * (608.f / 832), scale);
    const auto center = card.child(-.383140266f, y.border);
    const auto& textures = centered ? controlTextures : buttonTextures;
    panel(list, card.child(-.522113502f, y.background), textures.edge);
    medals(list, center, textures.pattern);
    const float u = scroll(centered ? (f.tick + 1) % 299 : phase[slot]);
    auto& stripe = picture(list, textures.pattern, card.child(-.383140266f, y.pattern), 239, 150, {u, 0, u + 1, 1});
    stripe.wrapU = stripe.wrapV = Wrap::mirror;
    for (auto& v : stripe.vertices) v.tint[3] = 200;
    picture(list, textures.border, center, 250, 166, {0, 0, 1, 1},
            {white, {241, 222, 255, 255}, {222, 253, 255, 255}, {197, 235, 255, 255}});
    auto tile = [&](Transform t, float w, float h, float repeatX, float repeatY, Colors colors) {
        auto& q = picture(list, textures.pattern, t, w, h, {0, 0, repeatX, repeatY}, colors);
        q.wrapU = q.wrapV = Wrap::repeat;
    };
    tile(card.child(40.8586502f, y.nameBar), 133, 22.6666698f, 18, 3, {blue, {0, 0, 148, 255}, {1, 1, 91, 255}, blue});
    if (populated) {
        label(list, font, card.child(40.3946419f, y.name), names[slot], 23.65f, 27.0500031f, {86, 74, 255, 0},
              {229, 255, 253, 255}, 129);
        constexpr std::u16string_view palClasses[] = {u"50cc", u"100cc", u"150cc"};
        constexpr std::u16string_view retroClasses[] = {u"500cc", u"200cc", u"150cc", u"100cc"};
        constexpr Color inks[] = {{141, 205, 255, 255}, {76, 207, 255, 255}, {82, 175, 238, 255}, {62, 171, 255, 255}};
        for (unsigned i = 0; i < (retro ? 4u : 3u); i++)
            label(list, font, card.child(-69.7164688f, y.rows[i]), retro ? retroClasses[i] : palClasses[i], 17.2f,
                  18.36f, {30, 20, 5, 0}, inks[i], 79);
    }
    tile(card.child(39.858654f, y.number), 134.333298f, 13.6666698f, 15, 2,
         {blue, black, {0, 0, 157, 0}, {0, 0, 102, 255}});
    tile(card.child(-72.4942703f, y.portraitBar), 70, 57, 10, 10, {blue, black, {0, 0, 157, 255}, black});
    if (populated) {
        rectangle(list, "mii/" + std::to_string(slot), card.child(-70.6053391f, y.portrait, .65f, .65f),
                  {-60, 120, 60, 0});
        cups(list, center, retro, textures.cupPrefix);
    } else {
        label(list, font, card.child(-72.6053619f, y.empty, 1, .6f), u"NEW", 34.4f, 39, {36, 83, 255, 0},
              {225, 255, 254, 255}, 68);
    }
    const bool focus = !centered && f.focus == int(slot);
    const int clicked = focus ? f.sinceClick : -1;
    light(list, card.child(-.383140296f, y.glow),
          centered       ? -1
          : clicked >= 0 ? clicked
                         : flash[slot],
          false, textures.border);
    light(list, card.child(-.383140296f, y.confirm), clicked, true, textures.border);
}

}  // namespace native::menu
