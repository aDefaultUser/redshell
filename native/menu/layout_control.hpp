#pragma once

#include "menu_draw.hpp"
#include "prompt/fonts/font.hpp"
#include "race/hud_layout.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace native::menu {

// A layout control with its placement and the animations of each group, restricted to that
// group's panes. Files is any archive view whose at(path) returns the file's bytes.
struct Control {
    race::layout::Placement placement;
    race::layout::Layout base;
    std::string images;
    std::map<std::string, race::layout::Animation, std::less<>> animations;

    template <class Files>
    Control(const Files& files, const std::string& folder, std::string_view control, std::string_view variant)
        : placement(race::layout::readControl(files.at(folder + "/ctrl/" + std::string(control) + ".brctr"), variant)),
          base(race::layout::readLayout(files.at(folder + "/blyt/" + placement.layout + ".brlyt"))),
          images(folder + "/timg/") {
        for (const auto& group : placement.groups) {
            const auto panes = base.groups.find(group.panes);
            for (const auto& [name, file] : group.animations) {
                auto animation = race::layout::readAnimation(files.at(folder + "/anim/" + file));
                if (panes != base.groups.end())
                    std::erase_if(animation.targets, [&](const auto& t) {
                        return std::find(panes->second.begin(), panes->second.end(), t.name) == panes->second.end();
                    });
                animations.emplace(group.name + "/" + name, std::move(animation));
            }
        }
    }
    void animate(race::layout::Layout& state, std::string_view group, std::string_view name, float frame) const;
    // The first child of the root takes the control position. Apply animations first.
    void place(race::layout::Layout& state, float dx, float dy = 0) const {
        placeAt(state, placement.position[0] + dx, placement.position[1] + dy);
    }
    void placeAt(race::layout::Layout& state, float x, float y) const;
};

// Emits the visible panes of a layout as quads. Images are named by folder and texture, or by
// pane through images. The race pages' layouts fill the display: their widescreen units scale
// to the 608-pixel display after the pane transforms, and the panes draw in order.
class Emitter {
public:
    using Rect = std::array<float, 4>;  // Left, top, right, bottom

    Emitter(const Font& font, std::vector<Quad>& out) : font(font), out(out) {}
    // Menu controls are placed in display units. Panes flagged for location adjustment narrow
    // to the 4:3 display, and panes draw in depth by their z, one quad layer per 20 units.
    static Emitter menu(const Font& font, std::vector<Quad>& out) {
        Emitter emitter(font, out);
        emitter.rootWidth = 1;
        emitter.adjust = 608.f / 832;
        emitter.depth = 1.f / 20;
        return emitter;
    }
    std::map<std::string, std::string, std::less<>> images;

    void layout(const race::layout::Layout& state, const std::string& folder);

private:
    struct Affine;
    const Font& font;
    std::vector<Quad>& out;
    float rootWidth = 0.7307692766f, adjust = 1, depth = 0;
    std::string prefix;
    std::optional<Rect> face;

    void pane(const race::layout::Layout& state, int index, const Affine& parent, float parentAlpha, bool influenced,
              float z);
    void picture(const race::layout::Layout& state, const race::layout::Pane& p, const Affine& m, std::uint8_t alpha,
                 float layer);
    void text(const race::layout::Layout& state, const race::layout::Pane& p, const Affine& m, std::uint8_t alpha,
              float layer);
    Vertex project(const Affine& m, float px, float py) const;
};

}  // namespace native::menu
