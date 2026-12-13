#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace native {

enum class MenuCue {
    none,
    title,
    license,
    move,
    back,
    accept,
    empty,
    occupied,
    create,
    guest,
    saved,
    finish,
    settings,
    options,
    single,
    mode,
    cancel,
    tab,
    multi,
    timeTrial,
    engineClass,
    driver,
    vehicle,
    transmission,
    drift,
    cup,
    startRace,
    raceIntro,
    skipIntro,
    raceGrid,
    raceGo,
    modEnter,
    modGrid,
    modTab,
    modBack,
    modExit,
    radio,
    pause,
    resume,
    pauseMove,
    pauseAccept,
    pauseQuit,
    // The flyover finished without a skip. Send it where skipIntro would be.
    introEnd,
    // Time Trials course, version and ghost pages: the confirm and back sounds alone.
    trialAccept,
    trialBack,
    // A Time Trial choice: Retry or Watch Replay stops the race audio for the next race,
    // Change Course or Change Character returns to the single player menu music.
    trialRestart,
    trialMenu
};

// Stereo, 32 kHz, signed 16-bit. Release the input archive after construction.
// Add the options stream separately for settings and Guest creation.
class MenuAudio {
public:
    explicit MenuAudio(std::span<const std::uint8_t> brsar, bool retro, bool idle = false);
    ~MenuAudio();
    MenuAudio(MenuAudio&&) noexcept;
    MenuAudio& operator=(MenuAudio&&) noexcept;

    // Choose the loader and title timing for a fresh profile or existing saves.
    // The legacy defaults are fresh PAL and populated Retro Rewind.
    void setExistingLicense(bool present);

    // Decode sound/strm/o_Option_32.brstm before using the options or creation pages.
    void setOptionMusic(std::span<const std::uint8_t> brstm);

    // The intro and starting grid use o_Crs_In_Fan.brstm and o_Start32_fan.brstm.
    void setRaceMusic(std::span<const std::uint8_t> intro, std::span<const std::uint8_t> grid);

    // Relative to sound/. A mod may replace the stream while retaining its gain.
    std::string courseMusicPath(unsigned musicId) const;
    void setCourseMusic(std::span<const std::uint8_t> brstm, unsigned musicId);

    // Enable the Luigi Circuit audience before raceIntro. Submit the
    // collision zone (-1 when absent) and one-based place before advance.
    void setAudience(bool enabled);
    void setAudienceZone(int zone);
    void setPlace(unsigned place);

    // Set the class before the grid. Submit signed speed relative to the
    // selected vehicle's top speed once per simulation step before advance.
    void setEngineClass(unsigned engineClass);
    void setEngine(unsigned vehicleId, float speedRatio, bool accelerate);

    // Supply the roster ID before the driver confirmation. Vehicle selection
    // keeps the same voice. The default driver is zero.
    void setDriver(unsigned driverId);

    // Optional timing supplied by a loader. The phase measures nanoseconds
    // after the retrace when the first 3 ms mixer interval begins. Set once
    // before playback. Omit it for the standard opening and timeout routes.
    void setMixerStart(unsigned tick, unsigned nanoseconds);

    // Fixed-clock presentation. Call once after each display step. titleStart
    // is the first black title submission (zero while still loading). The
    // returned stereo samples remain valid until the next call to advance.
    std::span<const std::int16_t> advance(unsigned tick, unsigned titleStart, MenuCue cue = MenuCue::none);

    // Alternatively drive the player directly by sample count.
    // Events start on the next 3 ms mixer boundary. Submit each only once.
    void confirmTitle();
    void confirmLicense();
    void move();
    void back();
    void accept();
    void render(std::span<std::int16_t> stereo);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// Legacy verification ranges, from the first audio block.
std::vector<std::int16_t> startupAudio(std::span<const std::uint8_t> brsar, bool retro);
std::vector<std::int16_t> idleStartupAudio(std::span<const std::uint8_t> brsar, bool retro);

// Trigger-relative clips, including the decoder's two-sample delay. Music
// stops at its loop boundary. MenuAudio above loops it for interactive use.
std::vector<std::int16_t> titleMusic(std::span<const std::uint8_t> brsar, bool retro);
std::vector<std::int16_t> titleConfirm(std::span<const std::uint8_t> brsar);

}  // namespace native
