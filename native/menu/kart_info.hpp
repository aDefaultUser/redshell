#pragma once

#include <memory>

#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {

class KartInfo {
public:
    KartInfo(bool retro, const Font& normal, const Font& extension, const MenuResources& files);
    // Draw immediately after the model preview and before the selectable buttons.
    void vehicle(DrawList&, const PageFrame&, unsigned driverId, unsigned vehicleId, unsigned vehicleRows) const;
    void handling(DrawList&, const PageFrame&, bool transmission = false) const;

    // Draw after the controls. The confirmation icon follows the Single Player section clock.
    void help(DrawList&, const PageFrame&, unsigned sectionAge, bool wheel) const;

private:
    struct Data;
    std::shared_ptr<const Data> data_;
};

}  // namespace native::menu
