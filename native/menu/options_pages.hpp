#pragma once

#include <memory>
#include <string_view>

#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

// Create one instance per section. The regular and extension fonts must remain alive.
// Draw once per visible submission starting at tick zero, before any section fade.
// Leave drawBackground off when using TitleRenderer::drawSection.
class OptionsPages {
public:
    OptionsPages(bool retro, const Font& normal, const Font& extension, const MenuResources& resources,
                 bool drawBackground = false);
    ~OptionsPages();

    void drawOptions(DrawList&, const PageFrame&);
    void drawLicenseSettings(DrawList&, const PageFrame&, unsigned slot = 0, std::u16string_view player = u"Player");

private:
    struct Data;
    std::unique_ptr<Data> data;
};

}  // namespace native::menu
