#pragma once

#include <memory>
#include <span>

#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

namespace native::menu {
class KartMenu {
public:
    KartMenu(bool retro, const Font& normal, const MenuResources& files);
    // Submit the preview before the stat panel, and the controls after Back.
    void preview(DrawList&, const PageFrame&, bool drift, unsigned rows = 0) const;
    // Vehicle IDs are row-major, with -1 for a locked slot. Specify columns
    // to disambiguate six rows of one vehicle from three rows of two.
    void vehicle(DrawList&, const PageFrame&, std::span<const int> vehicleIds, unsigned columns = 0) const;
    // Drift uses index 0 for the lower button, 1 for the upper button and 2 for Help.
    void drift(DrawList&, const PageFrame&, bool transmission = false) const;
    void drift(DrawList&, const PageFrame&, bool transmission, bool mirror) const;
    static int badgeHeight(unsigned count, unsigned columns = 0);

private:
    struct Data;
    std::shared_ptr<Data> data;
};
}  // namespace native::menu
