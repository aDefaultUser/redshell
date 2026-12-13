#include "layout.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string_view>

namespace {
using namespace port::layout;
void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "layout: %s\n", what);
        std::exit(EXIT_FAILURE);
    }
}

struct Actions {
    Control& control;
    Pane& parent;
    std::array<char, 8> sequence{};
    unsigned calls = 0;
    bool changeAttachment = false;
    bool hideAfterDraw = false;
    bool changePass = false;
    bool attachedAtMatrix = false;
    std::int32_t childPass{};

    void calculateSelf() {
        sequence[calls++] = 'S';
        control.transform.translation = {2.5f, -3, 12};
    }
    void calculateChildren() {
        sequence[calls++] = 'C';
        check(control.root.local.translation[0] == 0, "premature transform");
        control.transform.scale = {2, 4};
    }
    void updateAnimations() {
        sequence[calls++] = 'U';
        control.transform.translation[1] = -0.0f;
        control.transform.alpha = 39;
    }
    void animate() {
        sequence[calls++] = 'A';
        if (control.parent) {
            check(control.root.globalMatrix == parent.globalMatrix, "matrix inheritance");
            check(control.root.globalAlpha == parent.globalAlpha, "alpha inheritance");
        } else {
            check(control.root.globalAlpha == 254, "unexpected inherited alpha");
        }
        if (changeAttachment) control.parent = control.parent ? nullptr : &parent;
    }
    void calculateMatrices(bool inherited) {
        sequence[calls++] = 'M';
        attachedAtMatrix = inherited;
    }
    void drawLayout() {
        sequence[calls++] = 'D';
        if (hideAfterDraw) control.hidden = true;
        if (changePass) {
            control.allPasses = false;
            control.drawPass = 123;
        }
    }
    void drawChildren(std::int32_t pass) {
        sequence[calls++] = 'G';
        childPass = pass;
    }
    std::string_view trace() const { return {sequence.data(), calls}; }
};
} // namespace

int main() {
    Pane parent, root;
    for (unsigned i = 0; i < 12; ++i) parent.globalMatrix[i] = float(i) - 4.5f;
    parent.globalAlpha = 3;
    root.globalAlpha = 17;
    root.flags = 0x7c;
    Control control{root, &parent};
    Actions callbacks{control, parent};
    control.calculate(callbacks);
    check(callbacks.trace() == "SCU", "calculation order");
    check(root.local.translation[0] == 2.5f && root.local.translation[2] == 12, "position");
    check(std::bit_cast<std::uint32_t>(root.local.translation[1]) == 0x80000000u, "signed zero");
    check(root.local.scale == std::array<float, 2>{2, 4} && root.local.alpha == 39, "scale/opacity");
    check(root.globalAlpha == 17 && root.flags == 0x7c, "unrelated fields");

    constexpr std::int32_t passes[] = {0, -1, 7, std::numeric_limits<std::int32_t>::min()};
    unsigned cases = 0;
    for (auto pass : passes) {
        for (unsigned mask = 0; mask < 128; ++mask) {
            const bool all = mask & 1, matches = mask & 2, hidden = mask & 4, attached = mask & 8;
            Pane local;
            local.globalAlpha = 254;
            local.local.alpha = 5;
            Control widget{local, attached ? &parent : nullptr};
            widget.allPasses = all;
            widget.drawPass = matches ? pass : 6;
            widget.hidden = hidden;
            Actions draw{widget, parent};
            draw.changeAttachment = mask & 16;
            draw.hideAfterDraw = mask & 32;
            draw.changePass = mask & 64;
            widget.draw(pass, draw);
            const bool visible = (matches || all) && !hidden;
            const bool withChildren = visible && !draw.hideAfterDraw && !draw.changePass;
            check(draw.trace() == (!visible ? "" : withChildren ? "AMDG" : "AMD"), "draw order");
            if (visible) check(draw.attachedAtMatrix == (attached != draw.changeAttachment), "attachment");
            if (withChildren) check(draw.childPass == pass, "child pass");
            check(local.local.alpha == 5, "local alpha");
            if (!visible) check(local.globalAlpha == 254, "hidden parent copy");
            ++cases;
        }
    }
    unsigned lookups = 0;
    auto lookup = [&](std::string_view name) -> Pane& {
        ++lookups;
        check(name == "pane", "pane lookup");
        return root;
    };
    for (unsigned old = 0; old < 256; ++old) {
        for (unsigned visible = 0; visible < 256; ++visible) {
            root.flags = static_cast<std::uint8_t>(old);
            setPaneVisible(lookup, "pane", visible);
            check(root.flags == ((old & 0xfe) | visible), "pane visibility mask");
        }
    }
    check(lookups == 65536, "lookup count");
    std::printf("Layout passed, %u draw paths and %u visibility cases\n", cases, lookups);
}
