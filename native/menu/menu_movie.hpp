#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace native::menu {

// Row-major 4:2:0 video. Each chroma plane is half as wide and half as tall
// as the luma plane. Audio, when present, is interleaved left and right.
struct MoviePlanes {
    unsigned width{}, height{}, index{};
    std::vector<std::uint8_t> y, u, v;
    std::vector<std::int16_t> stereo;
};

class MenuMovie {
public:
    explicit MenuMovie(const std::filesystem::path& thp);
    // The decoder reuses its buffers. Consume the result before requesting another frame.
    const MoviePlanes& frame(unsigned index);
    unsigned frameCount() const { return static_cast<unsigned>(frames.size()); }
    float frameRate() const { return fps; }
    unsigned sampleRate() const { return rate; }
    unsigned width() const { return planes.width; }
    unsigned height() const { return planes.height; }

private:
    struct Frame {
        std::size_t start, picture, sound;
    };
    std::vector<std::uint8_t> file;
    std::vector<Frame> frames;
    MoviePlanes planes;
    float fps{};
    unsigned rate{};
    bool ready = false;
};

class TopMovie {
public:
    explicit TopMovie(const std::filesystem::path& thp);
    static constexpr unsigned firstTick = 2, width = 512, height = 192;
    // Tick zero is the first draw of the top menu. All six panels share
    // the same playback clock. The page draws its checker until movieStart.
    const MoviePlanes& at(unsigned menuTick, unsigned movieStart = firstTick);
    unsigned frameCount() const { return movie.frameCount(); }

private:
    MenuMovie movie;
};

// versus and battle are the VS and Battle select pages, one strip per game.
enum class MoviePage { single, engineClass, transmission, drift, cup, course, versus, battle };

class ButtonMovie {
public:
    // The course movie depends on the selected cup (0..7 in PAL menu order).
    // Custom Retro Rewind course lists have no preview movie.
    ButtonMovie(MoviePage page, const std::filesystem::path& filesDir, const std::filesystem::path& modDir = {},
                unsigned cup = 0);
    // Restart the page clock at zero on each visit. Before firstTick, leave
    // the old binding alone while the buttons enter and show the checker.
    static unsigned firstTick(MoviePage page, bool enteringBackward, bool fromSettings = false, bool retro = false);
    unsigned startTick(bool enteringBackward, bool fromSettings = false) const {
        return firstTick(page, enteringBackward, fromSettings, retro);
    }
    unsigned frameCount() const { return movie ? movie->frameCount() : 0; }
    std::optional<unsigned> frameIndex(unsigned tick, bool enteringBackward, bool fromSettings = false) const;
    const MoviePlanes* at(unsigned tick, bool enteringBackward, bool fromSettings = false);

private:
    MoviePage page;
    bool retro;
    std::optional<MenuMovie> movie;
};

}  // namespace native::menu
