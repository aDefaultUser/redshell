#pragma once

#include <array>
#include <string>
#include <vector>

#include "cup_logic.hpp"
#include "trial_logic.hpp"
#include "menu_draw.hpp"
#include "menu_navigation.hpp"
#include "menu_resources.hpp"
#include "top_footer.hpp"

namespace native::menu {

// Retain one instance for the page. Submit each visible tick, including ticks
// during the independent race confirmation window.
class CupMenu {
public:
    CupMenu(bool retro, const Font& normal, const Font& extension, const MenuResources& files);
    void draw(DrawList& out, const port::cup::Flow& flow);
    // Time Trials course, track version and ghost pages with their start dialog.
    void drawTrial(DrawList& out, const port::trial::Flow& flow, unsigned ghostMs);
    // The start dialog of a course flow drawn by another page (battle stages), while it is open.
    void dialog(DrawList& out, const port::trial::Flow& flow) const;

private:
    bool retro_;
    const Font& font_;
    Navigation navigation_;
    TopFooter footer_;
    std::u16string heading_, question_, ok_, courseHeading_, ghostHeading_;
    std::array<std::u16string, 4> choices_;
    // Track titles without the version marker, and the further versions' titles.
    std::vector<std::u16string> titles_;
    std::vector<std::vector<std::u16string>> versions_;
    std::array<port::license::Hover, 4> rows_{};
    std::array<int, 4> rowPhase_{};
    std::array<std::u16string, 4> captions_;
    std::vector<std::u16string> names_, tracks_;
    std::vector<std::string> icons_;
    std::array<port::license::Hover, 10> hover_{};
    std::array<int, 8> order_{};
    std::array<int, 10> phase_{}, glow_{};
    bool leftFirst_{};
    int movieId_ = -1;

    void advance(const port::cup::Flow& flow);
    void advanceRows(const port::trial::Flow& flow);
    void confirmation(DrawList& out, const port::cup::Dialog& dialog) const;
};
}  // namespace native::menu
