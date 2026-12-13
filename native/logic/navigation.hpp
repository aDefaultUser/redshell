#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace port::license {

struct Input {
    bool confirm{}, back{}, up{}, down{}, left{}, right{};
    float x{}, y{};  // Positive to the right and up.
    bool plus{}, costumePrev{}, costumeNext{};
    bool brake{}, drift{};
    // Dedicated trick controls, held state. Up and down tricks also follow up and down.
    bool trickUp{}, trickDown{}, trickLeft{}, trickRight{};
};

struct Direction {
    int x{}, y{};
    constexpr explicit operator bool() const { return x || y; }
    constexpr bool operator==(const Direction&) const = default;
};

struct Edges {
    Direction move{};
    bool confirm{}, back{};
};

struct Buttons {
    Direction held{};
    unsigned age{};
    bool confirmLocked = true, backLocked = true;
    bool up{}, down{}, left{}, right{};

    constexpr void lock() { confirmLocked = backLocked = true; }

    constexpr Edges poll(Input input) {
        const bool pad = input.up || input.down || input.left || input.right;
        // Opposing directions remain independently held for stick hysteresis.
        up = pad ? input.up : input.y > (up ? .33f : .67f);
        down = pad ? input.down : input.y < (down ? -.33f : -.67f);
        right = pad ? input.right : input.x > (right ? .33f : .67f);
        left = pad ? input.left : input.x < (left ? -.33f : -.67f);
        const Direction next{right ? 1 : left ? -1 : 0, up ? 1 : down ? -1 : 0};
        // A turn without passing through neutral continues the original repeat clock.
        age = next && held ? age + 1 : 0;
        held = next;
        Edges edges{age % 15 == 0 ? next : Direction{}, input.confirm && !confirmLocked, input.back && !backLocked};
        confirmLocked = input.confirm;
        backLocked = input.back;
        return edges;
    }
};

struct Rect {
    float x, y, halfWidth, halfHeight;
};

using Bounds = std::array<Rect, 5>;
enum class Focus : unsigned { first, second, third, fourth, settings };

// The control and its layout use separate scales in widescreen mode.
// Measure extents after both corners have rounded to layout coordinates.
constexpr Rect cardPane(unsigned index, float scale, float slide = 0.f) {
    constexpr float root = 1.000000119f, control = .95f * root;
    const bool top = index < 2;
    const float sx = control * (scale * (608.f / 832.f)), sy = control * scale;
    const float baseX = ((index % 2 ? 125.f : -125.f) + slide) * root + .333332002f * control;
    const float baseY = (top ? 55.f : -125.f) * root + (top ? 111.25f : -21.f) * control;
    const float x = baseX - .383140266f * sx;
    const float y = baseY + (top ? -74.1451416f : 72.9812851f) * sy;
    auto extent = [](float c, float r) { return std::max(c - (c - r), (c + r) - c); };
    return {x, y, extent(x, 125.f * sx), (y + 80.f * sy) - y};
}

constexpr Rect settingsPane{230.800034f, 197.800034f, 30.6000061f, 30.6000061f};

constexpr Bounds bounds(Focus focus) {
    Bounds panes{};
    for (unsigned i = 0; i < 4; ++i) panes[i] = cardPane(i, static_cast<unsigned>(focus) == i ? 1.15f : .87f);
    panes[4] = settingsPane;
    return panes;
}

struct Hover {
    enum class State { free, selecting, selected, releasing };
    State state = State::free;
    float frame{};

    constexpr void advance(bool focus, float releaseDuration = 6.f, float freeDuration = 10.f,
                           float selectedDuration = 10.f) {
        if (focus && (state == State::free || state == State::releasing)) {
            frame = state == State::free ? 0.f : (1.f - frame / releaseDuration) * 4.f;
            state = State::selecting;
        } else if (!focus && (state == State::selected || state == State::selecting)) {
            frame = state == State::selected ? 0.f : (1.f - frame / 4.f) * releaseDuration;
            state = State::releasing;
        }
        ++frame;
        if ((state == State::selecting && frame >= 4) || (state == State::releasing && frame >= releaseDuration)) {
            frame = 0;
            state = focus ? State::selected : State::free;
        } else if (state == State::free && frame >= freeDuration) {
            frame -= freeDuration;
        } else if (state == State::selected && frame >= selectedDuration) {
            frame -= selectedDuration;
        }
    }

    // The scale tracks have equal tangents. Preserve the layout player's
    // Hermite evaluation order when reversing partway through a track.
    constexpr float cardScale() const {
        if (state == State::free) return .87f;
        if (state == State::selected) return 1.15f;
        const bool selecting = state == State::selecting;
        const float start = selecting ? .87f : 1.15f;
        const float end = selecting ? 1.15f : .87f;
        const float tangent = selecting ? .0933333263f : -.0559999943f;
        const float last = selecting ? 3.f : 5.f;
        if (frame <= 0) return start;
        if (frame - last > -.001f) return end;
        const float inverse = 1.f / last;
        const float quadratic = inverse * (frame * frame);
        const float square = quadratic * inverse;
        const float cubic = frame * square;
        const float cube = cubic * inverse;
        const float left = 1.f + (2.f * cube - 3.f * square);
        const float right = -2.f * cube + 3.f * square;
        const float values = start * left + end * right;
        const float outgoing = tangent * (frame + (cubic - 2.f * quadratic));
        return tangent * (cubic - quadratic) + (outgoing + values);
    }
};

struct Cards {
    std::array<Hover, 4> hover{};
    Hover options{};

    constexpr void reset(Focus focus) {
        hover = {};
        options = {};
        if (focus == Focus::settings)
            options.state = Hover::State::selected;
        else
            hover[static_cast<unsigned>(focus)].state = Hover::State::selected;
    }

    constexpr void advance(Focus focus) {
        for (unsigned i = 0; i < hover.size(); ++i) hover[i].advance(i == static_cast<unsigned>(focus));
        options.advance(focus == Focus::settings, 5.f, 100.f, 92.f);
    }

    constexpr Bounds hitPanes(bool firstActive = false, bool reverse = false) const {
        Bounds panes{};
        // The final sliding row is still one tick short in the transform used
        // for the first directional input, before the next layout pass.
        const float slide = firstActive ? (reverse ? -608.f : 608.f) * (1.f - 9.f * .1f) : 0.f;
        for (unsigned i = 0; i < hover.size(); ++i)
            panes[i] = cardPane(i, hover[i].cardScale(), (i < 2) == reverse ? slide : 0.f);
        panes[4] = settingsPane;
        return panes;
    }
};

inline constexpr auto unreachable = std::numeric_limits<std::uint32_t>::max();

inline std::uint32_t distance(Rect a, Rect b, Direction direction) {
    const bool diagonal = direction.x && direction.y;
    auto behind = [diagonal](int sign, float from, float to, float radius, float other) {
        if (sign < 0) {
            from = -from;
            to = -to;
        }
        if (!sign) return false;
        if (diagonal) return to + other <= from || to <= from - radius;
        return to - other <= from || to <= from + radius;
    };
    if (!direction || behind(direction.x, a.x, b.x, a.halfWidth, b.halfWidth) ||
        behind(direction.y, a.y, b.y, a.halfHeight, b.halfHeight))
        return unreachable;
    float x = direction.x * a.halfWidth, y = direction.y * a.halfHeight;
    const float length = std::sqrt(x * x + y * y);
    if (length == 0) return unreachable;
    x *= 1.f / length;
    y *= 1.f / length;
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float along = dx * x + dy * y;
    if (along <= 0) return diagonal ? 0x80000000u + static_cast<int>(along) : unreachable;
    const float across = dx * y - dy * x;
    const float score = along + across * across;
    return score < float(unreachable) ? static_cast<std::uint32_t>(score) : unreachable;
}

inline Focus navigate(Focus focus, Direction direction, const Bounds& panes) {
    const auto from = static_cast<unsigned>(focus);
    unsigned chosen = from;
    std::array<std::uint32_t, 5> scores{};
    auto best = unreachable;
    for (unsigned i = 0; i < panes.size(); ++i) {
        scores[i] = i == from ? unreachable : distance(panes[from], panes[i], direction);
        if (scores[i] < best) {
            best = scores[i];
            chosen = i;
        }
    }
    if (chosen == from) return focus;
    for (unsigned i = 0; i < panes.size(); ++i) {
        if (scores[i] >= best + 3) continue;
        const float x = panes[i].x - panes[chosen].x, y = panes[i].y - panes[chosen].y;
        if (y > 3 || (y > -3 && (x < -3 || (x < 3 && y > 0)))) chosen = i;
    }
    return static_cast<Focus>(chosen);
}

}  // namespace port::license
