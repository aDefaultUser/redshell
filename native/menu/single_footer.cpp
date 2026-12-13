#include "single_footer.hpp"

#include <algorithm>
#include <stdexcept>

namespace native::menu {
namespace {
unsigned headerId(SingleFooter::Page page) {
    if (page == SingleFooter::Page::characters) return 0xd4a;
    if (page == SingleFooter::Page::classes) return 0xd49;
    return 0x7db;
}

// The last control sets the stagger of the reverse transition.
int cancelOffset(bool retro, SingleFooter::Page page, unsigned classCount) {
    if (page == SingleFooter::Page::characters) return retro ? 11 : 7;
    if (page == SingleFooter::Page::modes) return 3;
    if (!classCount) classCount = retro ? 4 : 3;
    if (classCount != 3 && classCount != 4) throw std::invalid_argument("Invalid engine class count");
    return classCount == 4 ? 3 : 1;
}

TopFooter::MessageIds helpMessages(bool retro, SingleFooter::Page page) {
    if (page == SingleFooter::Page::classes) return {0xbf4, 0xbf5, 0xbf6, 0xbf7, 0xbf8, 0xbf9};
    if (retro) return {0xbea, 0x2820, 0xbec, 0xbee, 0x2821, 0x2901};
    return {0xbea, 0xbeb, 0xbec, 0xbee};
}

// The footer fades one update ahead of the header. The first five updates
// on a return from class selection leave both captions transparent.
int helpOpacity(const PageFrame& frame, int cancelOffset) {
    int age = std::max(0, (frame.enteringBackward ? 12 + cancelOffset : 10) - int(std::min(frame.tick, 15u)));
    if (frame.sinceLeave >= 0)
        age = std::max(0, std::min(frame.sinceLeave, 14) + (frame.backward ? -cancelOffset : 2));
    else if (!frame.backward && frame.sinceClick == 33)
        age = 1;
    return 255 * std::max(0, 100 - age * age) / 100;
}
}  // namespace

SingleFooter::SingleFooter(bool retro, const Font& normal, const Font& extension, const MenuResources& files, Page page,
                           unsigned classCount)
    : navigation_(retro, normal, extension, files.message(0x7d1)),
      caption_(files.message(headerId(page))),
      retro_(retro),
      cancelOffset_(cancelOffset(retro, page, classCount)) {
    if (page != Page::characters) footer_.emplace(normal, files, helpMessages(retro, page));
}

void SingleFooter::help(DrawList& out, const PageFrame& frame, int choiceId) const {
    if (footer_) footer_->drawCaption(out, choiceId, helpOpacity(frame, cancelOffset_));
}

void SingleFooter::header(DrawList& out, const PageFrame& frame, std::u16string_view caption) const {
    auto state = frame;
    if (frame.enteringBackward) state.tick -= std::min(state.tick, unsigned(cancelOffset_));
    if (frame.backward && frame.sinceLeave >= 0) state.sinceLeave = std::max(-1, state.sinceLeave - cancelOffset_);
    navigation_.header(out, state, caption);
}

void SingleFooter::back(DrawList& out, const PageFrame& frame) const {
    // Only PAL fades the Back control. Its ten-step linear fade follows the title.
    int alpha = 255;
    if (!retro_) {
        int remaining = (frame.enteringBackward ? 13 + cancelOffset_ : 11) - int(std::min(frame.tick, 24u));
        if (frame.sinceLeave >= 0)
            remaining = std::min(frame.sinceLeave, 24) + (frame.backward ? -1 - cancelOffset_ : 1);
        alpha = 255 * (10 - std::clamp(remaining, 0, 10)) / 10;
    }
    const auto first = out.size();
    navigation_.back(out, frame);
    for (auto i = first; i < out.size(); ++i) {
        const auto pane = i - first;
        auto& quad = out[i];
        quad.layer = (retro_ ? 1.f : 0.f) + (pane == 0 ? 1.f : pane < 3 ? 0.f : 1.5f);
        if (quad.paint == Paint::texture) {
            for (auto& v : quad.vertices) v.tint[3] = v.tint[3] * alpha / 255;
        } else {
            quad.multiply[3] = quad.multiply[3] * alpha / 255;
        }
    }
}
}  // namespace native::menu
