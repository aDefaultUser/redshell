#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace port::title {

using Word = std::uint32_t;

struct Device {
    int type = -1;
    int channel = -1;
    bool connected = false;
    bool claimedByOther = false;
    std::uint16_t buttons = 0;
    std::uint16_t previous = 0;

    constexpr bool confirmEdge() const { return (buttons & ~previous & 1) != 0; }

    constexpr Word identity() const {
        constexpr Word kinds[]{0x11, 0x12, 0x13, 0x24};
        if (type < 0 || type >= 4) return 0;
        const auto port = channel < 0 || (type == 3 && !connected) ? 0u : (Word(channel) + 1u) << 8;
        return port | kinds[type];
    }
};

struct Selection {
    bool detected = false;
    std::optional<unsigned> bind;
};

// Four remote channels precede the four pads. A disconnected edge can
// consume the scan even though there is no device to bind.
constexpr Selection select(const std::array<Device, 8>& devices, bool assigned) {
    if (assigned) return {true, {}};
    for (unsigned i = 0; i < devices.size(); ++i) {
        const auto& d = devices[i];
        if (d.claimedByOther || (i < 4 && d.type == 4) || !d.confirmEdge()) continue;
        if (!d.connected) return {true, {}};
        return {true, i};
    }
    return {};
}

struct Controller {
    enum class Mode : Word { bound, searching, reconnect, verify };
    Word expected = 0;
    Word observed = 0;
    Mode mode = Mode::searching;

    constexpr bool ready() const { return mode == Mode::bound && expected && expected == observed; }

    constexpr void update(const Device& device, bool detected) {
        if (mode == Mode::searching && !detected) return;
        observed = device.identity();
        switch (mode) {
            case Mode::bound:
                return;
            case Mode::searching:
                if (!observed) return;
                break;
            case Mode::reconnect:
                if (!observed || !expected || ((observed ^ expected) & 0xff0) || !device.confirmEdge()) return;
                break;
            case Mode::verify:
                if (observed != expected || !device.confirmEdge()) return;
                break;
        }
        expected = observed;
        mode = Mode::bound;
    }
};

enum class Phase : Word { uninitialized, inactive, opening, entering, active, leaving, closed };
enum class Animation : Word { hide, fadeIn, show, fadeOut };

struct Change {
    Animation animation;
    float position = 0;
    bool normalized = false;
};

struct Group {
    Animation animation = Animation::hide;
    float frame = 0;
    std::uint16_t length = 0;

    constexpr std::optional<Change> fade(bool entering) const {
        const auto target = entering ? Animation::fadeIn : Animation::fadeOut;
        if (animation == (entering ? Animation::hide : Animation::show)) return Change{target};
        if (animation != (entering ? Animation::fadeOut : Animation::fadeIn)) return {};
        const float proportion = static_cast<float>(double(frame) / double(length));
        return Change{target, 1.f - proportion, true};
    }
};

struct Title {
    bool confirmed = false;
    int nextPage = -1;
    Word shownAt = 0;

    constexpr Change shown(Word frame) {
        shownAt = frame;
        return {Animation::show};
    }

    constexpr void activate() {
        confirmed = false;
        nextPage = -1;
    }

    template <class Actions>
    void update(Phase phase, bool topPage, const Controller& input, bool changingSection, bool idleReady, bool useMovie,
                Actions& actions) {
        if (topPage && input.ready()) confirmed = true;
        if (phase != Phase::active) return;
        if (confirmed) {
            nextPage = 0x65;
            actions.replace(0, 0.f);
            actions.sound(8, -1);
        } else if (topPage && !changingSection && idleReady) {
            if (useMovie) {
                actions.openPage(0x59, 0);
            } else {
                actions.prepareDemo();
                actions.markDemo();
                actions.setSection(0x44, 0);
                actions.changeSection(0, -1);
            }
        }
    }
};

struct Attract {
    bool movie = true;
    Word players = 4;
    Word mode = 3;
    Word battleType = 0;
    Word lastBattlePlayers = 4;

    constexpr void advance() {
        movie = !movie;
        if (movie) return;
        if (mode == 3) {
            lastBattlePlayers = players;
            players = 2;
            mode = 1;
        } else if (mode == 1) {
            if (players == 2 || players == 3) {
                ++players;
            } else if (players == 4) {
                mode = 3;
                if (lastBattlePlayers >= 2 && lastBattlePlayers <= 4)
                    players = lastBattlePlayers == 4 ? 2 : lastBattlePlayers + 1;
                if (battleType <= 1) battleType ^= 1;
            }
        }
    }
};

// The title driver advances this cue only while the title page is visible
// and its music is playing. The mod disables this particular driver.
struct MusicCue {
    std::int32_t previous;
    std::int32_t marker;
    bool ready;

    constexpr bool advance(bool retro, bool movie, std::int32_t position) {
        if (retro) return false;
        auto crossed = [&](int lead) {
            const auto at = static_cast<std::int32_t>(Word(marker) - Word(lead));
            return previous < at && at <= position;
        };
        const bool fade = movie && crossed(54000);
        ready = crossed(movie ? 0 : 121536);
        previous = position;
        return fade;
    }
};

struct Movie {
    bool confirmed = false;
    Word shownAt = 0;

    constexpr std::optional<Change> beforeUpdate(Phase phase, const Controller& input, Word frame, Animation current,
                                                 bool ready, Group group) {
        if (phase != Phase::entering && phase != Phase::active) return {};
        confirmed |= input.ready();
        if (current != Animation::hide || !ready) return {};
        shownAt = frame;
        return group.fade(true);
    }

    template <class Actions>
    void afterUpdate(Phase phase, bool changingSection, Animation current, Word frame, Actions& actions) const {
        if (phase != Phase::active) return;
        const bool skip = confirmed && !changingSection;
        if (!skip && (current == Animation::hide || frame - shownAt != 4200)) return;
        actions.setSection(0x3f, 0);
        actions.changeSection(0, -1);
        if (skip) actions.sound(8, -1);
    }
};

constexpr std::string_view picture(bool unlocked, unsigned variant) {
    constexpr std::string_view names[]{"mario1", "mario2", "peach", "luiji", "koopa"};
    if (!unlocked) return "mario_luiji";
    return variant < 5 ? names[variant] : std::string_view{};
}

}  // namespace port::title
