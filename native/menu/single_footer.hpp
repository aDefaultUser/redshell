#pragma once
#include <optional>
#include <string>

#include "menu_navigation.hpp"
#include "top_footer.hpp"

namespace native::menu {

class SingleFooter {
public:
    enum class Page { modes, classes, characters };
    // Supply the actual class count when the PAL Mirror class has been unlocked.
    SingleFooter(bool retro, const Font& normal, const Font& extension, const MenuResources& files,
                 Page page = Page::modes, unsigned classCount = 0);
    void help(DrawList& out, const PageFrame& frame) const { help(out, frame, frame.focus); }
    // The selected class ID may differ from the row index after an unlock or switch.
    void help(DrawList&, const PageFrame&, int choiceId) const;
    void header(DrawList& out, const PageFrame& frame) const { header(out, frame, caption_); }
    // The same header slot and fade with another caption.
    void header(DrawList&, const PageFrame&, std::u16string_view caption) const;
    void back(DrawList&, const PageFrame&) const;

private:
    std::optional<TopFooter> footer_;
    Navigation navigation_;
    std::u16string caption_;
    bool retro_;
    int cancelOffset_;
};

}  // namespace native::menu
