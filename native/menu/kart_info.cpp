#include "kart_info.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "menu_driver.hpp"
#include "menu_navigation.hpp"
#include "menu_new.hpp"
#include "top_footer.hpp"

namespace native::menu {
namespace {
constexpr float root = 1.000000119f;
constexpr float parentScale = root * 1.2f;
constexpr float baseX = parentScale * (.75f * (608.f / 832));
constexpr float baseY = parentScale * .85f;
constexpr float layer = 2.5f;

// The page moves at the pace of its last control when returning.
int remaining(const PageFrame& frame, int delay) {
    if (frame.sinceLeave >= 0)
        return std::clamp(std::min(frame.sinceLeave, 32) + 1 - (frame.backward ? delay : 0), 0, 10);
    return std::clamp(11 + (frame.enteringBackward ? delay : 0) - int(std::min(frame.tick, 32u)), 0, 10);
}

float slide(const PageFrame& frame, int delay, float stagger) {
    auto progress = [](float t) { return std::clamp(t, 0.f, 10.f) * .1f; };
    if (frame.sinceLeave >= 0) {
        float tick = float(std::min(frame.sinceLeave, 32) + 1);
        return frame.backward ? 608 * progress(tick - (delay - stagger)) : -608 * progress(tick - stagger);
    }
    float tick = float(std::min(frame.tick, 32u)) - 1;
    return frame.enteringBackward ? -608 * (1 - progress(tick - (delay - stagger)))
                                  : 608 * (1 - progress(tick - stagger));
}

struct Pane {
    float tx, ty, xx, yy, xy{}, zx{}, zy{};
    Vertex vertex(float x, float y, float u, float v, Color tint = white) const {
        const float px = xx * x + xy * y + tx, py = yy * y + ty;
        return {((px * (1.f / 304) * 304 + 304) * (2.f / 640)) - 1,
                ((py * (1.f / 228) * -228 + 228) * (2.f / 528)) - 1,
                u,
                v,
                tint,
                (zx * x + zy * y) * .05f};
    }

    Quad& rect(DrawList& out, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) const {
        auto& q = out.emplace_back();
        q.layer = layer;
        q.vertices = {vertex(x0, y0, u0, v0), vertex(x1, y0, u1, v0), vertex(x1, y1, u1, v1), vertex(x0, y1, u0, v1)};
        return q;
    }
};

void surround(DrawList& out, float x, float y, bool shadow) {
    const Pane p{x + baseX * (-58.6666641f), y + baseY * (shadow ? -1.17647052f : 1.17647052f), baseX * 1.2f,
                 baseY * .3f};
    auto& center = p.rect(out, 8, 8.5f, 82, -8.5f, 0, 0, 0, 0);
    center.paint = Paint::solid;
    center.multiply = shadow ? Color{0, 0, 0, 255} : Color{78, 78, 78, 255};
    const std::array<Color, 4> colors =
        shadow
            ? std::array<Color, 4>{{{0, 255, 255, 255}, {0, 0, 138, 255}, {0, 23, 158, 255}, {0, 255, 255, 255}}}
            : std::array<Color, 4>{{{206, 206, 206, 255}, {42, 42, 42, 255}, {33, 33, 33, 255}, {205, 205, 205, 255}}};
    for (std::size_t i = 0; i < 4; ++i) center.vertices[i].tint = colors[i];
    auto border = [&](Quad& q) {
        q.image = "control/timg/tt_window_vol1.tpl";
        q.high = shadow ? Color{0, 0, 0, 255} : Color{81, 81, 81, 255};
    };
    border(p.rect(out, 0, 16.5f, 82, 8.5f, 0, 0, 10.25f, 1));
    border(p.rect(out, 82, 16.5f, 90, -8.5f, 1, 0, 0, 3.125f));
    border(p.rect(out, 8, -8.5f, 90, -16.5f, 10.25f, 1, 0, 0));
    border(p.rect(out, 0, 8.5f, 8, -16.5f, 0, 3.125f, 1, 0));
}

void gauge(DrawList& out, float x, float y, float fraction, bool retro) {
    const Pane p{x + baseX * (-49.3333321f), y + baseY * 2.35294104f, baseX * fraction, baseY};
    auto& q = p.rect(out, 0, 1.25f, 90, -1.25f, 0, 0, 1, 1);
    q.image = "control/timg/tt_ability_graph_00.tpl";
    for (int i = 1; i < 4; ++i) q.vertices[i].tint = retro ? Color{230, 230, 230, 255} : Color{232, 212, 0, 255};
}

float fixed(float n) { return std::trunc(n * 64.f) / 64.f; }

void label(DrawList& out, float x, float y, const Font& font, std::u16string_view text) {
    // The text pane has 20 degrees of rotation around both the X and Y axes.
    constexpr float sine = .342020124f, cosine = .939692616f;
    const Pane p{x - baseX * 60,
                 y + baseY * 12.9411764f,
                 baseX * (.6f * cosine),
                 baseY * (.6f * cosine),
                 baseX * (.6f * (sine * sine)),
                 root * (-.6f * sine),
                 root * (.6f * (sine * cosine))};
    float units = 0;
    for (auto ch : text) units += font.lookup(ch).advance;
    const float scale = std::min(33.6000023f / font.width, 190.f / std::max(1.f, units));
    constexpr float top = 17.84375f;
    float cursor = 0;
    for (auto ch : text) {
        const auto& g = font.lookup(ch);
        const auto& sheet = font.sheets.at(g.sheet);
        const float left = std::fma(float(g.left), scale, cursor);
        const float right = std::fma(float(g.width), scale, left);
        auto& q = p.rect(out, fixed(left), top, fixed(right), -top, float(g.x - 1) / sheet.width,
                         float(g.y - 1) / sheet.height, float(g.x - 1 + g.width) / sheet.width,
                         float(g.y - 1 + font.cellHeight) / sheet.height);
        q.image = "font/kart_kanji_font.brfnt#" + std::to_string(g.sheet);
        q.paint = Paint::glyph;
        q.high = {203, 203, 203, 255};
        cursor = std::fma(float(g.advance), scale, cursor);
    }
}

unsigned driverRow(unsigned id, bool retro) {
    if (id < 24) return id;
    // Retro uses the first Mii rating row for all three body sizes.
    for (unsigned i = 0; i < 3; ++i)
        if (id - (24 + 6 * i) < 4) return retro ? 24 : 24 + i;
    throw std::invalid_argument("Unsupported driver for vehicle ratings");
}

using Ratings = std::array<std::array<int, 7>, 63>;

Ratings readRatings(const MenuResources& files) {
    const auto& bytes = files.at("parameter/machine_para.bin");
    Ratings ratings{};
    if (bytes.size() != ratings.size() * ratings.front().size() * 2)
        throw std::runtime_error("Invalid machine ratings");
    unsigned off = 0;
    for (auto& row : ratings)
        for (auto& rating : row) {
            const auto bits = std::uint16_t((unsigned(bytes[off]) << 8) | bytes[off + 1]);
            rating = std::bit_cast<std::int16_t>(bits);
            off += 2;
        }
    return ratings;
}
}  // namespace

struct KartInfo::Data {
    bool retro;
    const Font& font;
    const Font& icons;
    Navigation navigation;
    TopFooter drift;
    std::optional<TopFooter> transmission;
    std::u16string vehicleHeader, driftHeader, transmissionHeader, helpMessage;
    std::vector<NamePlate> names;
    std::array<std::u16string, 7> attributes;
    Ratings ratings;
    Data(bool mod, const Font& normal, const Font& extension, const MenuResources& files)
        : retro(mod),
          font(normal),
          icons(extension),
          navigation(mod, normal, extension, files.message(0x7d1)),
          drift(normal, files, {0xd17, 0xd16, 0xcee}),
          vehicleHeader(files.message(0xd4b)),
          driftHeader(files.message(0xce9)),
          helpMessage(files.message(0xced)),
          ratings(readRatings(files)) {
        // This inline command is silent in both versions of the help text.
        constexpr std::u16string_view skip{u"\x1a\x0802\x0017\0", 4};
        for (auto start = helpMessage.find(skip); start != helpMessage.npos; start = helpMessage.find(skip, start))
            helpMessage.erase(start, skip.size());
        if (retro) {
            transmission.emplace(normal, files, TopFooter::MessageIds{0x283a, 0x2839});
            transmissionHeader = files.message(0x2836);
        }
        for (unsigned i = 0; i < 36; ++i) {
            const unsigned id = i < 18 ? 0x238c + i : 0x23be + i - 18;
            names.emplace_back(retro, font, files, "control/ctrl/MachineSelectName",
                               files.message(id, "message/Common.bmg"));
        }
        for (unsigned i = 0; i < attributes.size(); ++i) attributes[i] = files.message(0xcef + i);
    }

    void header(DrawList& out, const PageFrame& frame, int delay, std::u16string_view text) const {
        auto state = frame;
        if (frame.enteringBackward) state.tick -= std::min(state.tick, unsigned(delay - 2));
        if (frame.backward && frame.sinceLeave >= 0) state.sinceLeave = std::max(-1, state.sinceLeave - (delay - 2));
        navigation.header(out, state, text);
    }

    void back(DrawList& out, const PageFrame& frame, int delay) const {
        const int alpha = retro ? 255 : (10 - remaining(frame, delay)) * 255 / 10;
        const auto first = out.size();
        navigation.back(out, frame);
        for (auto i = first; i < out.size(); ++i) {
            auto& q = out[i];
            const auto pos = i - first;
            q.layer = (retro ? 1.f : 0.f) + (pos == 0 ? 1.f : pos < 3 ? 0.f : 1.5f);
            if (q.paint == Paint::texture) {
                for (auto& v : q.vertices) v.tint[3] = v.tint[3] * alpha / 255;
            } else
                q.multiply[3] = q.multiply[3] * alpha / 255;
        }
    }
};

KartInfo::KartInfo(bool retro, const Font& normal, const Font& extension, const MenuResources& files)
    : data_(std::make_shared<Data>(retro, normal, extension, files)) {}

void KartInfo::vehicle(DrawList& out, const PageFrame& frame, unsigned driverId, unsigned vehicleId,
                       unsigned vehicleRows) const {
    const auto& d = *data_;
    if (vehicleId >= d.names.size()) throw std::invalid_argument("Invalid vehicle selection");
    const int delay = std::array{6, 6, 7, 9}.at(vehicleRows - 3);
    const auto& driver = d.ratings.at(driverRow(driverId, d.retro));
    const auto& machine = d.ratings.at(27 + vehicleId);
    d.header(out, frame, delay, d.vehicleHeader);
    d.names.at(vehicleId).draw(out, slide(frame, delay, 0));
    constexpr std::array stagger{0.f, .1f, .3f, .6f, 1.f, 1.5f, 2.3f};
    for (unsigned i = 0; i < stagger.size(); ++i) {
        const float x = (-240 + 1.2f * slide(frame, delay, stagger[i])) * root;
        const float y = (40 + 1.2f * (65 - float(i) * 25)) * root;
        surround(out, x, y, true);
        surround(out, x, y, false);
        // Speed has five extra points of headroom on the display scale.
        const int bonus = i == 0 ? 10 : 5;
        gauge(out, x, y, float(driver[i] + machine[i] + bonus) / (25 + bonus), d.retro);
        label(out, x, y, d.font, d.attributes[i]);
    }
    d.back(out, frame, delay);
}

void KartInfo::handling(DrawList& out, const PageFrame& frame, bool transmission) const {
    const auto& d = *data_;
    constexpr int delay = 4;
    int age = std::max(0, (frame.enteringBackward ? 14 : 10) - int(std::min(frame.tick, 14u)));
    if (frame.sinceLeave >= 0)
        age = std::max(0, std::min(frame.sinceLeave, 14) + (frame.backward ? -2 : 2));
    else if (!frame.backward && frame.sinceClick == 33)
        age = 1;
    const auto& footer = transmission ? d.transmission.value() : d.drift;
    footer.drawCaption(out, frame.focus, 255 * std::max(0, 100 - age * age) / 100);
    d.header(out, frame, delay, transmission ? d.transmissionHeader : d.driftHeader);
    d.back(out, frame, delay);
}

void KartInfo::help(DrawList& out, const PageFrame& frame, unsigned sectionAge, bool wheel) const {
    const auto& d = *data_;
    drawHelpDialog(out, d.font, d.icons, d.helpMessage, frame, sectionAge, wheel);
}

}  // namespace native::menu
