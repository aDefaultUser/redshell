#pragma once
#include <functional>
#include <memory>

#include "title.hpp"

namespace native {

class MenuResources;
enum class Section { title, creation, options, licenseSettings, singlePlayer, black, multiplayer };

class TitleRenderer {
public:
    static constexpr int width = 608;
    static constexpr int height = 456;
    explicit TitleRenderer(const Title& title);
    ~TitleRenderer();
    TitleRenderer(const TitleRenderer&) = delete;
    TitleRenderer& operator=(const TitleRenderer&) = delete;
    // Start at zero for the initial title or a return from a menu.
    // The screen fade is separate and only applies on initial entry.
    Bytes draw(std::uint8_t blackAlpha, const std::function<void()>& drawPrompt = {}, float elapsed = 4);

    // During the first ten exit ticks draw the existing prompt with its
    // uninterrupted clock. The next page starts on tick exitDuration.
    static constexpr unsigned exitDuration = 10;
    Bytes drawMenu(float elapsed, const std::function<void()>& drawControls = {});

    // Load the two menu texture sets once while the title context is active.
    void loadSectionArt(const MenuResources& menuOther, const MenuResources& menuSingle);

    // The section clock starts at zero on the first background submission,
    // including one hidden by the screen fade. Models sit below the ribbons.
    Bytes drawSection(Section type, unsigned elapsed, std::uint8_t blackAlpha,
                      const std::function<void()>& drawControls = {}, const std::function<void()>& drawModel = {},
                      float fraction = 0.f);

private:
    Bytes finish(std::uint8_t blackAlpha, const std::function<void()>& drawControls);
    Bytes compose(unsigned sharpAlpha, std::uint8_t blackAlpha, const std::function<void()>& drawControls);
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace native
