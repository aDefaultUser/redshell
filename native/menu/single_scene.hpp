#pragma once

#include "scene.hpp"
#include "back/back_renderer.hpp"
#include "menu_class.hpp"
#include "menu_movie.hpp"
#include "menu_options.hpp"
#include "menu_renderer.hpp"
#include "menu_single.hpp"
#include "menu_driver.hpp"
#include "kart_menu.hpp"
#include "kart_info.hpp"
#include "cup_menu.hpp"
#include "driver/driver_renderer.hpp"
#include "single_footer.hpp"
#include "series_menu.hpp"

namespace native::menu {

class SingleScene {
public:
    SingleScene(const std::filesystem::path& files, const std::filesystem::path& mod,
                const MenuResources& archive,const Font& normal,const Font& extension);
    void model(const Display& display);
    void draw(const Display& display,DrawList& layers);

private:
    void drawPreview(const Display&);
    void playMovie(ButtonMovie&, const PageFrame&, bool fromSettings = false);

    bool retro;
    back::BackRenderer backdrop;
    back::BackSelection selection;
    Renderer renderer;
    SingleMenu modes;
    SingleFooter modeFooter, classFooter, driverFooter;
    std::optional<SingleSettingsButton> settings;
    ClassMenu classes;
    DriverMenu drivers;
    driver::Renderer preview;
    KartMenu karts;
    KartInfo info;
    CupMenu cups;
    SeriesMenu series;
    std::vector<std::u16string> stages;  // battle stage names by menu index
    ButtonMovie modeVideo, classVideo, transmissionVideo, driftVideo, cupVideo, versusVideo, battleVideo;
    int selectedDriver{-1}, selectedVehicle{-1};
    unsigned selectedCostume{};
};

}
