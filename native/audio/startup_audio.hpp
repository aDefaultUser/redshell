#pragma once

#include <cstdint>
#include <memory>
#include <optional>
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
    // Time Trials course, version and ghost pages and the battle pages: the confirm and back
    // sounds alone.
    trialAccept,
    trialBack,
    // A Time Trial choice: Retry or Watch Replay stops the race audio for the next race,
    // Change Course or Change Character returns to the single player menu music.
    trialRestart,
    trialMenu,
    // Next on a VS series choice page that asks for the next course: the race music
    // stops and the single player music returns with the course page.
    seriesCourses
};

// What the local player's item roulette awarded on a race update: nothing, an item, or a
// thunder cloud, which has its own sound (ItemHolderPlayer_update, 0x80797928).
enum class RouletteAward { none, item, thunderCloud };

// The battle clock's countdown second (0x807125D4): the highest n from 10 down to 1 whose
// n.000 seconds the time left reached on this update from above n on the previous one, or 0.
// Without a previous update every second counts as above.
unsigned battleCountdownSecond(std::optional<unsigned> previousMs, unsigned remainingMs);

// Finish music of the local player: Grand Prix first, other higher and lower
// places, then Time Trial results without a ghost and a win or loss against one.
enum class FinishMusic { firstPlace, higherPlace, lowerPlace, trial, ghostWon, ghostLost };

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

    // The intro and Grand Prix grid use o_Crs_In_Fan.brstm and o_Start32_fan.brstm,
    // a Time Trial grid o_Start2_32_fan.brstm. Choose the mode before raceIntro or raceGrid.
    void setRaceMusic(std::span<const std::uint8_t> intro, std::span<const std::uint8_t> grid,
                      std::span<const std::uint8_t> trialGrid);
    void setTimeTrial(bool trial);

    // Relative to sound/. A mod may replace the stream while retaining its gain.
    std::string courseMusicPath(unsigned musicId) const;
    void setCourseMusic(std::span<const std::uint8_t> brstm, unsigned musicId);
    // The final lap's fast course music, with the gain of the bank's fast sound. An
    // empty stream restarts the course stream from its beginning at the given pitch.
    std::string fastMusicPath(unsigned musicId) const;
    void setFastMusic(std::span<const std::uint8_t> brstm, unsigned musicId, float pitch = 1);

    // A Retro Rewind course's numbered normal streams after the first (_N2, _N3, ...),
    // in order. Set after setCourseMusic. Empty for other courses.
    void setCourseSegments(std::span<const std::vector<std::uint8_t>> brstms);
    // A course's replacement race wave group (RWSD then RWAR) for the final lap
    // fanfare, or empty for the bank's. The fast stream follows the fanfare's length.
    void setLapFanfare(std::span<const std::uint8_t> group);
    // Submit before advance on the update the local player crosses a flagged
    // checkpoint: 2 starts the final lap music, 1 the next numbered normal stream.
    void checkpoint(unsigned flags);

    // Submit before advance on the update the local player starts the final lap
    // or finishes. The final lap fanfare plays once per race. The finish stream
    // replaces the course stream until the next race or the menus.
    void finalLap();
    std::string finishMusicPath(FinishMusic music) const;
    void finishRace(std::span<const std::uint8_t> brstm, FinishMusic music);

    // Enable the Luigi Circuit audience before raceIntro. Submit the
    // collision zone (-1 when absent) and one-based place before advance.
    void setAudience(bool enabled);
    void setAudienceZone(int zone);
    void setPlace(unsigned place);

    // Submit before advance on each race update, and on no other tick: whether the local
    // player's roulette asks for its loop (it updated, the awarding update included, and the
    // player has not finished) and what it awarded. Ticks without a race update, such as a
    // pause, keep the loop as the last update left it. A new race or a quit stops it.
    void itemRoulette(bool loop, RouletteAward award);
    // Submit the time left before advance on each battle update for the last ten seconds' tones.
    void battleClock(unsigned remainingMs);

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
