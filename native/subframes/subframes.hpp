#pragma once

#include "../art/title_renderer.hpp"
#include "capture.hpp"

namespace native::driver {
class Renderer;
struct State;
}  // namespace native::driver

namespace native::menu {
class MenuScene;
struct Display;
}  // namespace native::menu

namespace native::subframes {

void drawPreview(menu::Renderer& renderer, driver::Renderer& preview, driver::State pose);

// The menu scheduler already knows the next display. Prepare its geometry
// once, then reuse it when the simulation reaches that display.
class Sequence {
public:
    Bytes base(TitleRenderer& background, menu::MenuScene& scene, const menu::Display& display);
    Bytes motion(TitleRenderer& background, menu::MenuScene& scene, const menu::Display& display,
                 const menu::Display& next, float fraction);

private:
    Frame current, upcoming;
    bool ready{};
    menu::DrawList blended;

    void controls(float fraction);
    void model(float fraction);
};

}  // namespace native::subframes
