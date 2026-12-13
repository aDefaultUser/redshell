#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "logic/battle_logic.hpp"
#include "logic/series_logic.hpp"
#include "logic/trial_logic.hpp"
#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

// Message text without its control sequences. A number argument (control group 2) is written
// out when given, as in the rules page's count ("Races: 4" on Retro Rewind).
std::u16string plainMessage(std::u16string_view text, std::optional<unsigned> number = {});

// The VS and Battle select and rules pages from the edition's controls, layouts, animations and
// messages, and the Check Teams and battle stage pages drawn as bars with the edition's texts.
// The select page shows one movie strip per game (bind the page's ButtonMovie first), Rules and
// the focused button's help. A rules row shows its committed choice and, on the focused row,
// the cursor, with the cursor option's help. The select and rules animations advance with the
// flow's age, so drawing a tick again draws the same.
class SeriesMenu {
public:
    SeriesMenu(bool retro, const Font& normal, const MenuResources& files);
    ~SeriesMenu();
    std::u16string heading(bool battle) const { return battle ? battleHeading_ : versusHeading_; }
    std::u16string rulesHeading() const { return rulesHeading_; }
    std::u16string stageHeading() const { return stageHeading_; }
    void select(DrawList& out, const PageFrame& frame, const port::series::SelectFlow& flow, bool battle) const;
    void versusRules(DrawList& out, const PageFrame& frame, const port::series::RulesFlow& flow) const;
    void battleRules(DrawList& out, const PageFrame& frame, const port::battle::RulesFlow& flow) const;
    // Registration slots alternate teams, the player's first. Without colors every racer is alone.
    void teams(DrawList& out, const port::series::TeamsFlow& flow, bool colors) const;

    // Battle stage groups and the group's stages, named by menu index. A later round lists the
    // round wins by side and the points so far in registration order.
    struct Standing {
        bool later{}, teams{};
        unsigned target{};
        std::array<unsigned, 12> points{}, wins{};
    };
    void groups(DrawList& out, const port::battle::GroupFlow& flow, std::span<const std::u16string> stages,
                const Standing& standing) const;
    void stages(DrawList& out, const port::trial::Flow& flow, std::span<const std::u16string> stages,
                unsigned first) const;

private:
    struct Row {
        std::u16string label, value;
        bool choice{};  // Left and Right change the value
    };
    struct Pages;
    bool retro_;
    const Font& font_;
    std::u16string versusHeading_, battleHeading_, rulesHeading_, stageHeading_;
    std::unique_ptr<Pages> pages_;

    void page(DrawList& out, int alpha, int focus, const std::vector<Row>& rows, std::u16string_view footer) const;
    template <class Flow>
    void rules(DrawList& out, const PageFrame& frame, const Flow& flow, bool battle, unsigned count) const;
    // Draws within width, narrowing the text when it is wider.
    void text(DrawList& out, std::u16string_view value, float x, float y, float size, Color color, int alpha,
              float align, float width) const;
};

}  // namespace native::menu
