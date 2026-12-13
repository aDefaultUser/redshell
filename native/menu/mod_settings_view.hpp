#pragma once

#include <memory>

#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

namespace port::mod_settings {
struct Flow;
}

namespace native::menu {

// For other Retro pages, call once after building the list and before submitting it.
// Use flow.settings.selector[1][1] after leaving the Menu settings. This view
// already applies its own palette and retains the old one during editing.
void applyModColors(DrawList& out, unsigned palette);

// One instance for each originating section. Keep the section resources and
// both fonts alive. Draw once per visible update, after the section background.
class ModSettings {
public:
    ModSettings(const Font& normal, const Font& extension, const MenuResources& resources);
    ~ModSettings();
    void draw(DrawList&, const PageFrame&, const port::mod_settings::Flow&);

private:
    struct Data;
    std::unique_ptr<Data> data;
};

}  // namespace native::menu
