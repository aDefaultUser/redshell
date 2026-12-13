#pragma once

#include <array>
#include <cstdint>

namespace port::layout {

struct Transform {
    std::array<float, 3> translation{};
    std::array<float, 2> scale{1, 1};
    std::uint8_t alpha = 255;
};

struct Pane {
    Transform local;
    std::array<float, 12> globalMatrix{};
    std::uint8_t globalAlpha = 255;
    std::uint8_t flags{};

    void setVisible(std::uint8_t visible) {
        flags = static_cast<std::uint8_t>((flags & 0xfeu) | visible);
    }
};

struct Control {
    Pane& root;
    const Pane* parent = nullptr;
    Transform transform{};
    std::int32_t drawPass = 0;
    bool allPasses = false;
    bool hidden = false;

    bool accepts(std::int32_t pass) const { return allPasses || drawPass == pass; }
    bool visible(std::int32_t pass) const { return accepts(pass) && !hidden; }

    void calculate(auto& callbacks) {
        callbacks.calculateSelf();
        callbacks.calculateChildren();
        callbacks.updateAnimations();
        root.local = transform;
    }

    void draw(std::int32_t pass, auto& callbacks) {
        if (!visible(pass)) return;
        if (parent) {
            root.globalMatrix = parent->globalMatrix;
            root.globalAlpha = parent->globalAlpha;
        }
        callbacks.animate();
        // Animation may have attached or detached the control.
        callbacks.calculateMatrices(parent != nullptr);
        callbacks.drawLayout();
        if (visible(pass)) callbacks.drawChildren(pass);
    }
};

inline void setPaneVisible(auto&& findPane, auto name, std::uint8_t visible) {
    findPane(name).setVisible(visible);
}

} // namespace port::layout
