#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

#include "engine_logic.hpp"

namespace port::kart {

using engine::Vehicles;
using license::Direction;
using license::Input;
using license::Rect;

inline constexpr int pageId = 0x6c, driverPage = 0x6b, transmissionPage = 0x10e, driftPage = 0x6d;
inline constexpr int cupPage = 0x6e, stagePage = 0x78;
inline constexpr unsigned heading = 0xd4b, helpMessage = 0xced;
enum class Phase { entering, active, leaving, finished };
enum class Action { none, focus, choose, back, help, dismiss };

struct Target {
    int page = -1, section = -1;
    unsigned delay{};
    bool backward{};
    int vehicle = -1;
    unsigned setting{};
};

constexpr int weight(unsigned id) {
    constexpr int sizes[] = {1, 0, 2, 2, 0, 0, 0, 1, 0, 2, 1, 2, 0, 0, 0, 1, 1, 1, 1, 2, 1, 2, 2, 2,
                             0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 1, 0, 2, 1, 1, 2};
    return id < std::size(sizes) ? sizes[id] : -1;
}

constexpr unsigned message(int vehicle) {
    if (vehicle < 0 || vehicle >= 36) return 9999;
    return (vehicle < 18 ? 9100 : 9132) + vehicle;
}

struct Unlocks {
    std::uint32_t high{};

    static constexpr Unlocks fromFlags(std::uint32_t, std::uint32_t high) { return {high}; }

    constexpr int count(int size, bool bike) const {
        int n = 0;
        for (int row = 0; row < 6; ++row) n += available(size, bike, row);
        return n;
    }

    constexpr bool available(int size, bool bike, int row) const {
        if (size < 0 || size > 2 || row < 0 || row >= 6) return false;
        if (row < 3) return true;
        // Save bits 34 to 51 group each model by vehicle type, then weight.
        const int bit = (bike ? 11 : 2) + 3 * size + (row - 3);
        return (high & (1u << bit)) != 0;
    }

    // All six lists share the tallest layout, even in a restricted class.
    constexpr int rows() const {
        int n = 3;
        for (int size = 0; size < 3; ++size) n = std::max({n, count(size, false), count(size, true)});
        return n;
    }
};

struct Timeline {
    int button{}, previous = -1;
    unsigned frame{}, elapsed{};
    Phase phase = Phase::entering;
    Target target{};
    bool pending{}, reverse{};
    license::Buttons buttons{};

    constexpr bool ready() const { return phase == Phase::active && !pending; }
    constexpr bool finished() const { return phase == Phase::finished; }

protected:
    constexpr void reset(int first, bool backwards) {
        *this = {};
        button = first;
        reverse = backwards;
    }

    // Entry represents the first update. A request starts its exit next tick.
    constexpr void advance(unsigned duration) {
        ++elapsed;
        if (phase == Phase::entering && frame == duration) {
            phase = Phase::active;
            frame = 0;
        } else if (phase == Phase::active && pending) {
            phase = Phase::leaving;
            frame = 0;
            pending = false;
        } else if (phase == Phase::leaving && frame == duration + target.delay) {
            phase = Phase::finished;
        } else
            ++frame;
    }

    constexpr float slide(unsigned duration, unsigned start) const {
        if (phase == Phase::active || finished()) return 0;
        const unsigned offset = reverse ? duration - 10 - start : start;
        const int local = int(frame) - int(offset) - (phase == Phase::leaving ? int(target.delay) : 0);
        const float travel = local <= 0 ? 0.f : local >= 10 ? 1.f : .1f * local;
        const float value = phase == Phase::entering ? travel - 1.f : travel;
        return reverse && value != 0.f ? -value : value;
    }

    constexpr Action focus(int next) {
        previous = button;
        button = next;
        buttons.lock();
        return Action::focus;
    }

    constexpr Action request(Target next) {
        target = next;
        reverse = next.backward;
        pending = true;
        return reverse ? Action::back : Action::choose;
    }
};

struct Flow : Timeline {
    bool retro{};
    Unlocks unlocks{};
    unsigned driver{};
    Vehicles restriction = Vehicles::both;
    std::array<license::Hover, 12> hover{};
    bool showTransmission{};

    explicit constexpr Flow(bool isRetro = false, Unlocks flags = {})
        : retro(isRetro), unlocks(isRetro ? Unlocks{0xffffcu} : flags), showTransmission(isRetro) {
        enter(0, Vehicles::both);
    }

    constexpr int columns() const { return restriction == Vehicles::both ? 2 : 1; }
    constexpr int rows() const { return rowCount; }
    constexpr int count() const { return rows() * columns(); }
    constexpr std::span<const int> vehicleIds() const { return std::span{vehicles}.first(count()); }
    constexpr int buttonVehicle(int index) const { return index >= 0 && index < count() ? vehicles[index] : -1; }
    constexpr int vehicle() const { return buttonVehicle(button); }
    constexpr int rememberedVehicle() const { return selected; }
    constexpr unsigned message() const { return kart::message(vehicle()); }
    constexpr unsigned stagger(int index) const {
        if (index < 0 || index >= count()) return 0;
        constexpr unsigned starts[4][6] = {{0, 2, 6}, {0, 1, 3, 6}, {0, 1, 2, 4, 7}, {0, 1, 2, 4, 6, 9}};
        return starts[rows() - 3][index / columns()];
    }
    constexpr unsigned duration() const { return 10 + stagger(count() - 1); }
    constexpr float position(int index = -1) const { return slide(duration(), stagger(index)); }

    constexpr void enter(unsigned driverId, Vehicles mode, int remembered = -1, bool backwards = false) {
        driver = driverId;
        restriction = mode;
        rowCount = unlocks.rows();
        vehicles.fill(-1);
        // Confirmation, unlike a hover, survives a return through the
        // driver and engine screens. Incompatible drivers start on row one.
        if (remembered >= 0) selected = remembered;
        int first = 0;
        const int size = weight(driver);
        for (int column = 0; column < columns(); ++column) {
            const bool bike = mode == Vehicles::bikes || column != 0;
            int index = column;
            for (int row = 0; row < 6; ++row) {
                if (!unlocks.available(size, bike, row)) continue;
                vehicles[index] = size + row * 3 + (bike ? 18 : 0);
                if (vehicles[index] == selected) first = index;
                index += columns();
            }
        }
        reset(first, backwards);
        hover = {};
        hover[button].state = license::Hover::State::selected;
        animate();
    }

    constexpr Rect pane(int index, bool firstActive = false) const {
        if (index < 0 || index >= count()) return {};
        const int row = index / columns();
        constexpr int top[] = {110, 120, 130, 142}, spacing[] = {110, 80, 65, 55};
        constexpr float height[] = {52, 37, 30, 22.5f}, width[] = {73, 74, 74, 67.05f};
        constexpr float root = 1.000000119f;
        float x = columns() == 1 ? 140.f : 65.f + 150.f * (index % 2);
        const float y = (top[rows() - 3] - spacing[rows() - 3] * row) * root;
        const float w = columns() == 1 ? (rows() == 3 ? 144.f : 143.5f) : width[rows() - 3];
        const float h = columns() == 1 && rows() == 6 ? 24.5f : height[rows() - 3];
        // The first input uses the preceding layout, one tick short of arrival.
        if (firstActive && row == (reverse ? 0 : rows() - 1)) x += (reverse ? -608.f : 608.f) * (1.f - 9.f * .1f);
        const float center = x * root, radius = w * root;
        return {center, y, std::max(center - (center - radius), center + radius - center), y + h * root - y};
    }

    static std::uint32_t score(Rect from, Rect to, Direction d) {
        // Only vertical movement wraps. Diagonal fallback follows the same
        // projection as the class list, even at the outer corners.
        if (!d.y) return license::distance(from, to, d);
        if (d.x) return engine::score(from, to, d);
        float along = d.y * (to.y - from.y);
        if (along <= std::max(from.halfHeight, to.halfHeight)) along += 456.f;
        // Retain the layout's one-ULP rounding when normalizing the
        // vertical unit vector. Integer scores differ at the wrap seam.
        float unit = 1.f;
        if (from.halfHeight == 22.5f)
            unit = 1.000000119f;
        else if (from.halfHeight == 30.f || from.halfHeight == 30.0000038f)
            unit = .99999994f;
        const float across = (to.x - from.x) * unit;
        return static_cast<std::uint32_t>(along * unit + across * across);
    }

    int navigate(Direction d, bool firstActive = false) const {
        int next = button;
        if (!d) return next;
        const Rect from = pane(button, firstActive);
        auto best = license::unreachable;
        for (int i = 0; i < count(); ++i) {
            if (i == button || vehicles[i] < 0) continue;
            const auto to = pane(i, firstActive);
            const auto score = Flow::score(from, to, d);
            if (score == license::unreachable) continue;
            if (best == license::unreachable || score + 2 < best) {
                best = score;
                next = i;
            }
        }
        return next;
    }

    Action step(Input input) {
        if (finished()) return Action::none;
        advance(duration());
        const auto action = ready() ? handle(input) : Action::none;
        if (!finished()) animate();
        return action;
    }

private:
    int rowCount = 3, selected = -1;
    std::array<int, 12> vehicles{};

    constexpr void animate() {
        for (int i = 0; i < count(); ++i) hover[i].advance(i == button, 6.f, 100.f, 92.f);
    }

    Action handle(Input input) {
        const auto edges = buttons.poll(input);
        const auto next = navigate(edges.move, frame == 0);
        if (next != button) return focus(next);
        if (edges.confirm && vehicle() >= 0) {
            selected = vehicle();
            return request({showTransmission ? transmissionPage : driftPage, -1, 31, false, selected});
        }
        if (edges.back) return request({driverPage, -1, 0, true});
        return Action::none;
    }
};

// The transmission page reuses drift's two large buttons. The upper control
// has index one. Drift and transmission store different values per choice.
struct DriftFlow : Timeline {
    bool retro{}, transmission{}, showTransmission{};
    unsigned saved = 2;
    int nextPage = cupPage;
    std::array<license::Hover, 3> hover{};
    Phase helpPhase = Phase::finished;
    unsigned helpFrame{};
    bool helpPending{};

    explicit constexpr DriftFlow(bool isRetro = false) : retro(isRetro), showTransmission(isRetro) { enter(); }

    constexpr void enter(unsigned value = 2, bool backwards = false, bool isTransmission = false) {
        transmission = isTransmission;
        saved = value;
        reset(saved == (transmission ? 3u : 1u) ? 0 : 1, backwards);
        helpPhase = Phase::finished;
        helpFrame = 0;
        helpPending = false;
        hover = {};
        hover[button].state = license::Hover::State::selected;
        animate();
    }

    constexpr int page() const { return transmission ? transmissionPage : driftPage; }
    constexpr int count() const { return transmission ? 2 : 3; }
    constexpr bool help() const { return helpPhase != Phase::finished; }
    constexpr bool ready() const { return Timeline::ready() && !help(); }
    constexpr unsigned heading() const { return transmission ? 0x2836 : 0xce9; }
    constexpr unsigned message() const {
        if (transmission) return button ? 0x2839 : 0x283a;
        return button == 0 ? 0xd17 : button == 1 ? 0xd16 : 0xcee;
    }
    constexpr unsigned setting() const {
        if (button == 2) return saved;
        return transmission ? (button ? 1 : 3) : (button ? 2 : 1);
    }
    constexpr unsigned duration() const { return 14; }
    constexpr unsigned stagger(int i) const { return i == 0 ? 4 : i == 2 ? 1 : 0; }
    constexpr float position(int i = -1) const { return slide(duration(), stagger(i)); }

    constexpr Rect pane(int index, bool firstActive = false) const {
        if (index == 2) return {230.800034f, 190.800018f, 30.6000061f, 30.6000061f};
        float x = 100.000015f;
        if (firstActive && index == int(reverse)) x = reverse ? 39.2000237f : 160.800003f;
        return {x, index ? 80.0000076f : -60.0000076f, 160.500015f, 57.5000076f};
    }

    int navigate(Direction d, bool firstActive = false) const {
        const Rect from = pane(button, firstActive);
        int next = button;
        auto best = license::unreachable;
        for (int i = 0; i < count(); ++i) {
            if (i == button) continue;
            const auto score = license::distance(from, pane(i, firstActive), d);
            if (score < best) {
                best = score;
                next = i;
            }
        }
        return next;
    }

    Action step(Input input) {
        if (finished()) return Action::none;
        advance(duration());
        Action action = Action::none;
        if (help()) action = stepHelp(input);
        if (ready()) action = handle(input);
        if (!finished()) animate();
        return action;
    }

private:
    bool confirmHeld{};
    constexpr void animate() {
        for (int i = 0; i < 3; ++i) hover[i].advance(i == button, i == 2 ? 5.f : 6.f, 100.f, 92.f);
    }

    Action stepHelp(Input input) {
        if (helpPending) {
            helpPending = false;
            if (helpPhase == Phase::active) helpPhase = Phase::leaving;
            helpFrame = 0;
        } else if (helpPhase == Phase::entering && helpFrame == 10) {
            helpPhase = Phase::active;
            helpFrame = 0;
            confirmHeld = true;
        } else if (helpPhase == Phase::leaving && helpFrame == 10) {
            helpPhase = Phase::finished;
            buttons = {};
        } else
            ++helpFrame;
        if (helpPhase == Phase::active) {
            const bool confirm = !confirmHeld && input.confirm;
            confirmHeld = input.confirm;
            if (confirm) {
                helpPending = true;
                return Action::dismiss;
            }
        }
        return Action::none;
    }

    Action handle(Input input) {
        const auto edges = buttons.poll(input);
        const auto next = navigate(edges.move, frame == 0);
        if (next != button) return focus(next);
        if (edges.confirm) {
            if (button == 2) {
                helpPhase = Phase::entering;
                helpFrame = 0;
                helpPending = true;
                return Action::help;
            }
            saved = setting();
            return request({transmission ? driftPage : nextPage, -1, 31, false, -1, saved});
        }
        if (edges.back) return request({!transmission && showTransmission ? transmissionPage : pageId, -1, 0, true});
        return Action::none;
    }
};

}  // namespace port::kart
