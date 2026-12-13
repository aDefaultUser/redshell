#include <SDL3/SDL.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "archive.hpp"
#include "art/title_renderer.hpp"
#include "audio/startup_audio.hpp"
#include "audio/wave.hpp"
#include "intro.hpp"
#include "live_input.hpp"
#include "logic/title.hpp"
#include "menu/grand_prix.hpp"
#include "menu/input.hpp"
#include "menu/race_pages.hpp"
#include "menu/scene.hpp"
#include "menu/trial_results.hpp"
#include "presentation.hpp"
#include "prompt/fonts/message.hpp"
#include "prompt/prompt.hpp"
#include "race/battle.hpp"
#include "race/course_assets.hpp"
#include "race/race_frame.hpp"
#include "race/race_scene.hpp"
#include "race/race_timing.hpp"
#include "race/trial_ghost.hpp"
#include "strap.hpp"
#include "subframes/subframes.hpp"

namespace {
using namespace native;
using namespace port::title;
using Edition = port::opening::Edition;
using Path = std::filesystem::path;

using menu::Input;
using menu::number;
using menu::Screen;
using menu::Script;

// Retro Rewind's speed for a course stream replayed as the fast version.
constexpr float retroFastPitch = 1.06f;

std::uint8_t opacity(std::uint8_t from, std::uint8_t to, float fraction) {
    return std::uint8_t(std::lround(std::lerp(float(from), float(to), fraction)));
}

struct Caption {
    float offset;
    std::u16string text;
};

Caption readCaption(const Archive& controls, const Archive& language) {
    auto& bytes = controls.at("press_start/ctrl/PressStart.brctr");
    auto word = [&](unsigned i) {
        return (std::uint32_t(bytes.at(i)) << 24) | (std::uint32_t(bytes.at(i + 1)) << 16) |
               (std::uint32_t(bytes.at(i + 2)) << 8) | bytes.at(i + 3);
    };
    if (word(0) != 0x62637472 || word(4) != 0x00020001 || word(14) != 0x007000c0)
        throw std::runtime_error("Unsupported title control");
    const auto y = std::bit_cast<float>(word(160));
    if (!std::isfinite(y) || std::abs(y) > 228) throw std::runtime_error("Invalid title prompt position");
    return {-y, readMessage(language.at("message/Menu.bmg"), word(188))};
}

struct TitleScene {
    TitleRenderer background;
    PressStart caption;
    port::display::Fader fade;
    Controller controller;
    port::title::Title page;
    std::array<Device, 8> devices{};
    unsigned elapsed{};
    menu::MenuFlow flow;
    menu::MenuScene menus;
    menu::Display visible;
    subframes::Sequence sequence;
    int nextSection = -1;
    struct Requests {
        bool replacePage{}, confirmation{};
        void replace(int, float) { replacePage = true; }
        void sound(int id, int) { confirmation = id == 8; }
        void openPage(int, int) {}
        void prepareDemo() {}
        void markDemo() {}
        void setSection(int, int) {}
        void changeSection(int, int) {}
    };

    TitleScene(const native::Title& art, const Font& font, const Caption& prompt, const Path& files,
               const MenuResources& resources, const Path& mod, bool existing)
        : background(art),
          caption(font, prompt.text, prompt.offset),
          flow(!mod.empty(), existing),
          menus(files, mod, resources, font, existing, background) {
        flow.setTrialCatalog({[=](unsigned cup, unsigned race) { return trial::courseVariants(files, mod, cup, race); },
                              [=](unsigned cup, unsigned race, unsigned variant, unsigned engineClass) {
                                  return trial::staffGhost(files, mod, cup, race, variant, engineClass);
                              }});
        flow.setBattleStages(course::battleArenaCount(files, mod));
        fade.duration = 20;
        fade.begin(port::display::Fade::in);
        page.activate();
        devices[4] = Device{3, 0, true};
    }

    bool confirmTitle(bool confirm) {
        auto& pad = devices[4];
        pad.previous = pad.buttons;
        pad.buttons = confirm ? 1 : 0;
        if (elapsed < fade.duration) return false;
        const auto selection = select(devices, controller.ready());
        controller.update(pad, selection.detected);
        Requests requests;
        page.update(Phase::active, true, controller, false, false, false, requests);
        return requests.replacePage;
    }

    Bytes draw(Input input, bool interpolate) {
        const auto prev = visible.page;
        visible = flow.step(input, !flow.started() && confirmTitle(input.confirm));
        fade.advance();
        if (visible.page == Screen::end) {
            nextSection = visible.section;
            return {};
        }
        if (visible.page != Screen::title) {
            if (interpolate) return sequence.base(background, menus, visible);
            return background.drawSection(
                visible.backdrop, visible.sectionAge, visible.black, [&] { menus.draw(visible); },
                [&] { menus.drawModel(visible); });
        }
        if (prev != Screen::title) elapsed = 0;
        auto drawPrompt = [&] { caption.draw(elapsed + 1); };
        auto image = visible.titleExit < 0 ? background.draw(fade.alpha, drawPrompt, elapsed)
                                           : background.drawMenu(unsigned(visible.titleExit), drawPrompt);
        ++elapsed;
        return image;
    }
    Bytes motion(float fraction) {
        if (visible.page == Screen::end) return {};
        if (visible.page != Screen::title)
            return sequence.motion(background, menus, visible, flow.nextDisplay(), fraction);
        if (flow.nextDisplay().page != Screen::title) return {};
        auto drawPrompt = [&] { caption.draw(elapsed + fraction); };
        if (visible.titleExit >= 0) return background.drawMenu(visible.titleExit + fraction, drawPrompt);
        auto nextFade = fade;
        nextFade.advance();
        return background.draw(opacity(fade.alpha, nextFade.alpha, fraction), drawPrompt, elapsed - 1 + fraction);
    }
    bool done() const { return nextSection >= 0; }
    // Show the main menu again after leaving a Grand Prix.
    void returnFromRace() {
        flow.returnFromRace();
        nextSection = -1;
    }
    void returnToTrialSetup(bool character) {
        flow.returnToTrialSetup(character);
        nextSection = -1;
    }
    void continueSeries(const race::Selection& next) {
        flow.continueSeries(next);
        nextSection = -1;
    }
};

// The disc and Retro Rewind open streams by case-insensitive name, in the order given.
Path findStream(const Path& folder, std::initializer_list<std::string_view> names) {
    const auto same = [](std::string_view a, std::string_view b) {
        return std::ranges::equal(a, b,
                                  [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
    };
    std::error_code error;
    for (const auto name : names)
        for (const auto& entry : std::filesystem::directory_iterator(folder, error))
            if (same(entry.path().filename().string(), name) && entry.is_regular_file(error)) return entry.path();
    return {};
}

// A Grand Prix finish fanfare by final place. No sixth place was observed. It
// takes the higher places' fanfare as the upper half of the field.
FinishMusic placeMusic(unsigned place) {
    return place == 1 ? FinishMusic::firstPlace : place <= 6 ? FinishMusic::higherPlace : FinishMusic::lowerPlace;
}

MenuCue cupCue(grand_prix::Action action) {
    using Action = grand_prix::Action;
    switch (action) {
        case Action::pause: return MenuCue::pause;
        case Action::resume: return MenuCue::resume;
        case Action::move: return MenuCue::pauseMove;
        case Action::accept: return MenuCue::pauseAccept;
        case Action::quit: return MenuCue::pauseQuit;
        case Action::none: break;
    }
    return MenuCue::none;
}

struct Startup {
    Intro introduction;
    DisplayFrame opening;
    bool interpolate{};
    MenuCue cue{};
    // Race music events of this tick, and the highest lap the player has reached.
    bool finalLap{};
    unsigned checkpointMusic{};
    std::optional<FinishMusic> finishMusic;
    unsigned lapReached{};
    // The local roulette and the battle clock as this tick's race update left them, if it had one.
    struct Roulette {
        bool loop{};
        RouletteAward award{};
    };
    std::optional<Roulette> roulette;
    std::optional<unsigned> battleClock;
    bool retro;
    bool existing;
    Path files, mod;
    MenuResources resources;
    std::unique_ptr<StrapRenderer> artwork;
    native::Title art;
    Font font;
    Caption prompt;
    std::unique_ptr<TitleScene> title;
    // The title renderer owns the EGL context used by every later scene.
    std::unique_ptr<race::RaceScene> track;
    std::unique_ptr<grand_prix::Flow> cup;
    std::unique_ptr<menu::RacePages> pages;
    std::optional<race::Selection> chosen;
    // Time Trials: the finish pages, the last attempt and this session's records by
    // cup, course, track version and class. Nothing is saved.
    std::unique_ptr<trial_results::Flow> results;
    trial_results::Summary summary;
    std::shared_ptr<const trial::Recording> attempt;
    std::map<std::array<unsigned, 4>, trial_results::Records> records;
    // Up and Down held at any tick the race was held stay away from the race until
    // released, so a direction from the menu starts no wheelie.
    bool maskUp{}, maskDown{};
    float overlayFraction{};
    unsigned tick{}, titleStart{}, reveal{};
    Bytes pixels;

    Startup(const Path& files, const Path& mod, bool hasPlayer)
        : introduction(mod.empty() ? Edition::pal : Edition::retro),
          retro(!mod.empty()),
          existing(hasPlayer),
          files(files),
          mod(mod),
          resources(files, mod) {
        artwork = std::make_unique<StrapRenderer>(files / "Boot/Strap/eu/English.szs");
        const auto ui = mod.empty() ? files / "Scene/UI" : mod / "UI";
        const auto common = loadArchive(ui / "Title.szs");
        const auto localized = loadArchive(ui / (mod.empty() ? "Title_E.szs" : "Title_U.szs"));
        art = loadTitle(common, localized);
        font = readFont(resources.at("kart_kanji_font.brfnt"));
        prompt = mod.empty() ? readCaption(common, localized)
                             : readCaption(loadArchive(mod / "Assets/ReplacedAssets.szs"), localized);
    }
    // A Grand Prix ends in the menus, so only the end of the recovered menu route stops.
    bool done() const { return !track && title && title->done(); }

    MenuAudio makeAudio() const {
        const auto music = files / "sound/strm";
        MenuAudio audio(readFile(files / "sound/revo_kart.brsar"), retro);
        audio.setExistingLicense(existing);
        audio.setOptionMusic(readFile(music / "o_Option_32.brstm"));
        audio.setRaceMusic(readFile(music / "o_Crs_In_Fan.brstm"), readFile(music / "o_Start32_fan.brstm"),
                           readFile(music / "o_Start2_32_fan.brstm"));
        return audio;
    }

    // A bank stream path relative to sound/. Some bank names differ from the disc's in case.
    Path discStream(const std::string& bank) const {
        const auto path = files / "sound" / bank;
        const auto found = findStream(path.parent_path(), {path.filename().string()});
        return found.empty() ? path : found;
    }

    course::CourseSelection courseOf(const race::Selection& choice) const {
        if (choice.battle != race::Battle::none)
            return course::selectBattle(files, mod, race::battleArena(choice, retro));
        return course::selectGrandPrix(files, mod, choice.cup, choice.race, choice.variant);
    }

    // The file stem Retro Rewind gives a replaced course's own streams, or empty for a disc course.
    // Battle stages play their slot's disc music.
    std::string replacedStem(const race::Selection& choice) const {
        if (!retro || choice.battle != race::Battle::none) return {};
        const auto course = courseOf(choice);
        return course.archive.starts_with("Tracks/") ? Path(course.archive).stem().string() : std::string{};
    }

    // A finish stream, replaced by the course's own copy when it has one (<stem>_<bank file name>).
    Path finishStream(const MenuAudio& audio, FinishMusic music) const {
        const auto bank = audio.finishMusicPath(music);
        if (const auto stem = replacedStem(*chosen); !stem.empty())
            if (auto own = findStream(mod / "strm", {stem + "_" + Path(bank).filename().string()}); !own.empty())
                return own;
        return discStream(bank);
    }

    std::span<const std::int16_t> audioStep(MenuAudio& audio) const {
        if (cue == MenuCue::driver) audio.setDriver(title->flow.driverId());
        // A Time Trial has no flyover. Its course music is chosen on the grid cue of the handoff.
        if (cue == MenuCue::raceIntro || (cue == MenuCue::raceGrid && !track)) {
            // Audio begins two ticks before the first camera view.
            const auto& choice = chosen.value();
            audio.setEngineClass(choice.engineClass);
            audio.setTimeTrial(choice.trial != race::Trial::none);
            const auto course = courseOf(choice);
            const auto stem = replacedStem(choice);
            const auto own = mod / "strm";
            Path music, fast;
            std::vector<Bytes> segments;
            Bytes fanfare;
            bool replay = false;
            if (!stem.empty()) {
                // A replaced course without its own fast version replays the normal one faster.
                music = findStream(own, {stem + "_N.brstm"});
                fast = findStream(own, {stem + "_final.brstm", stem + "_F.brstm"});
                replay = fast.empty() && !music.empty();
                // Numbered normal streams follow while each next one exists. Checkpoints select them.
                for (unsigned part = 2; !music.empty(); ++part) {
                    const auto next = findStream(own, {stem + "_N" + std::to_string(part) + ".brstm"});
                    if (next.empty()) break;
                    segments.push_back(readFile(next));
                }
                if (const auto group = findStream(own, {stem + "_GRP_RACE.brwsd"}); !group.empty())
                    fanfare = readFile(group);
            }
            if (music.empty()) music = discStream(audio.courseMusicPath(course.musicId));
            if (fast.empty() && !replay) fast = discStream(audio.fastMusicPath(course.musicId));
            audio.setCourseMusic(readFile(music), course.musicId);
            audio.setCourseSegments(segments);
            audio.setFastMusic(replay ? Bytes{} : readFile(fast), course.musicId, replay ? retroFastPitch : 1);
            audio.setLapFanfare(fanfare);
            // A replacement course may reuse a music slot, so name the PAL Luigi Circuit directly.
            audio.setAudience(!retro && course.courseId == 8);
        }
        if (track) {
            const auto& frame = track->logicalFrame();
            const auto& driver = frame.racers.front();
            // Time Trials and battles have no rank chimes.
            if (chosen->trial == race::Trial::none && chosen->battle == race::Battle::none)
                audio.setPlace(frame.status.place);
            audio.setAudienceZone(driver.state.audienceZone);
            audio.setEngine(driver.entry.vehicleId, std::copysign(driver.state.speedRatio, driver.state.speed),
                            driver.accelerate);
        }
        if (checkpointMusic) audio.checkpoint(checkpointMusic);
        if (finalLap) audio.finalLap();
        if (finishMusic) audio.finishRace(readFile(finishStream(audio, *finishMusic)), *finishMusic);
        if (roulette) audio.itemRoulette(roulette->loop, roulette->award);
        if (battleClock) audio.battleClock(*battleClock);
        return audio.advance(tick, titleStart, cue);
    }

    Bytes motion(float fraction) {
        if (track) return drawRace(fraction);
        if (title && tick >= reveal) return title->motion(fraction);
        if (!artwork || tick < 4) return {};
        auto preview = introduction;
        const auto next = preview.advance(false);
        if (next.image != opening.image || next.blackAlpha == opening.blackAlpha) return {};
        return artwork->draw(opening.image, opacity(opening.blackAlpha, next.blackAlpha, fraction));
    }

    void advance(Input input) {
        cue = MenuCue::none;
        finalLap = false;
        checkpointMusic = 0;
        finishMusic.reset();
        roulette.reset();
        battleClock.reset();
        if (++tick < 4) return;
        if (artwork) {
            opening = introduction.advance(input.confirm);
            pixels = artwork->draw(opening.image, opening.blackAlpha);
            if (introduction.finished()) {
                artwork.reset();
                // Measured fixed-clock loading schedule. Loading normally takes
                // 27 ticks, followed by two setup and five submission ticks.
                // In the late start window the mod advances the fade underneath
                // the black display before presentation resumes.
                const unsigned ready = tick + 27 + 2;
                titleStart = ready + 5;
                if (ready >= 600 && ready < 700) {
                    if (retro) {
                        titleStart = std::max(titleStart, 699u);
                        reveal = 704;
                    } else {
                        titleStart = 705;
                    }
                }
            }
            return;
        }
        if (tick < titleStart) return;
        if (!title) title = std::make_unique<TitleScene>(art, font, prompt, files, resources, mod, existing);
        if (!track) {
            const bool wasInMenu = !title->flow.raceSelection();
            auto drawn = title->draw(input, interpolate);
            const auto selection = title->flow.raceSelection();
            const bool trial = selection && selection->trial != race::Trial::none;
            cue = wasInMenu && selection ? (trial ? MenuCue::raceGrid : MenuCue::raceIntro) : title->flow.sound();
            if (wasInMenu && selection) chosen = selection;
            if (tick >= reveal && !drawn.empty()) pixels = std::move(drawn);
            const int section = title->nextSection;
            if (!selection || (section != port::cup::raceSection && section != port::trial::raceSection &&
                               section != port::trial::watchSection))
                return;
            cup = std::make_unique<grand_prix::Flow>(*selection, retro, title->flow.racePlan());
            startRace(*selection);
            track->advance(input);
            raceCues();
        } else {
            advanceCup(input);
            if (!track) return;
        }
        pixels = drawRace(0);
    }

    void startRace(const race::Selection& selection) {
        track = std::make_unique<race::RaceScene>(files, mod, selection);
        lapReached = 1;
        if (!pages) pages = std::make_unique<menu::RacePages>(files, mod);
        results.reset();
        if (selection.trial != race::Trial::none) {
            using Mode = trial_results::Mode;
            const auto mode = selection.trial != race::Trial::watch ? Mode::drive
                              : selection.recording                 ? Mode::replay
                                                                    : Mode::watch;
            results = std::make_unique<trial_results::Flow>(retro, mode);
        }
        // The cup pages draw over the race HUD target and hide the HUD behind them.
        auto& hud = track->layers().hud;
        hud = [this, draw = std::move(hud)](const race::RaceFrame& frame) {
            if (draw && cup->displayed().hud && (!results || results->displayed().hud)) draw(frame);
            std::array<unsigned, grand_prix::fieldSize> drivers{};
            for (unsigned i = 0; i < drivers.size(); ++i) drivers[i] = frame.racers[i].entry.driverId;
            pages->draw(*cup, drivers, overlayFraction);
            if (results) pages->draw(*results, summary, overlayFraction);
        };
    }

    void raceCues() {
        if (track->skippedIntro()) cue = MenuCue::skipIntro;
        else if (track->introEnding()) cue = MenuCue::introEnd;
        const auto& status = track->logicalStatus();
        if (status.phase == race::Phase::grid && !status.gridTick) cue = MenuCue::raceGrid;
        if (status.phase == race::Phase::racing && status.gridTick == port::cup::RaceTiming::raceStart)
            cue = MenuCue::raceGo;
        checkpointMusic |= status.musicFlags;
        // The roulette asks for its loop while it updates and the local player has not finished,
        // which in a battle means the round has not ended (0x80715648). The award has its sound
        // regardless.
        const auto& frame = track->logicalFrame();
        const auto& spin = frame.items.roulettes.front();
        const bool finished = frame.racers.front().finishMs || status.scoresFinal;
        roulette = {spin.spun && !finished, spin.awarded == race::Item::none           ? RouletteAward::none
                                            : spin.awarded == race::Item::thunderCloud ? RouletteAward::thunderCloud
                                                                                       : RouletteAward::item};
        if (chosen->battle != race::Battle::none) battleClock = status.remainingMs;
        // A lap counts once, even when the player crosses back over the line.
        if (const auto lap = track->logicalFrame().racers.front().lap; lap > lapReached) {
            lapReached = lap;
            finalLap = lap == status.laps;
        }
    }

    bool held() const { return cup->holding() || (results && results->holding()); }
    bool driving() const { return cup->driving() && (!results || results->driving()); }

    void advanceCup(Input input) {
        maskUp = input.up && (maskUp || held());
        maskDown = input.down && (maskDown || held());
        // A pause holds the race from the tick after it opens through the resume tick.
        if (!held()) {
            auto controls = driving() ? input : Input{};
            controls.up = controls.up && !maskUp;
            controls.down = controls.down && !maskDown;
            track->advance(controls);
            raceCues();
        } else {
            track->hold(input);
        }
        const auto& frame = track->logicalFrame();
        const auto& status = frame.status;
        if (!cup->finished() && status.phase == race::Phase::finish && cup->selection().trial != race::Trial::none) {
            cup->finishTrial();
            // A watched recording only repeats. Its finish is not an attempt.
            if (chosen->trial == race::Trial::watch) {
                results->finishWatch();
            } else {
                finishMusic = trialMusic(frame.racers.front().finishMs);
                finishAttempt(frame);
            }
        } else if (status.timeUp) {
            // The clock and controls stop at the limit. Scores, ranks and the round's winner are
            // taken once, from the update the round stops scoring.
            if (!cup->finished()) cup->endBattle();
            if (status.scoresFinal && !cup->battleScored()) {
                const auto round = track->battleResult();
                rider::Grid grid{};
                for (unsigned i = 0; i < grid.size(); ++i) grid[i] = frame.racers[i].entry;
                cup->scoreBattle(grid, round.points, round.winner);
            }
        } else if (!cup->finished() && status.phase == race::Phase::finish) {
            std::array<grand_prix::Racer, grand_prix::fieldSize> field{};
            rider::Grid grid{};
            for (unsigned i = 0; i < field.size(); ++i) {
                field[i] = {frame.racers[i].finishMs, frame.racers[i].progress};
                grid[i] = frame.racers[i].entry;
            }
            // The clock at the crossing excludes the finishing update.
            cup->finish(grid, field, grand_prix::timerMs(std::max(status.elapsed, 1u) - 1), status.laps);
            const auto& result = cup->result();
            const auto human = std::ranges::find(result, 0u, &grand_prix::Standing::racer);
            finishMusic = placeMusic(unsigned(human - result.begin()) + 1);
        }
        if (const auto action = cup->step(input, {status.phase, status.gridTick}); action != grand_prix::Action::none)
            cue = action == grand_prix::Action::accept && cup->choosingCourse() ? MenuCue::seriesCourses : cupCue(action);
        if (results && trialStep(input, {status.phase, status.gridTick})) return;
        if (cup->toMenu() || cup->toCourses()) {
            // The display already faded to black. Keep that frame until the menu draws.
            const auto next = cup->toCourses() ? std::optional(cup->cupState().next()) : std::nullopt;
            results.reset();
            pages.reset();
            track.reset();
            cup.reset();
            if (next) {
                title->continueSeries(*next);
            } else {
                title->returnFromRace();
            }
            return;
        }
        if (cup->startRace()) {
            chosen = cup->selection();
            startRace(*chosen);
            track->advance({});
            cue = MenuCue::raceIntro;
        }
    }

    // Retro Rewind plays the Time Trial fanfare after every observed attempt. On PAL a
    // ghost race compares the finish with the ghost's recorded time, and a tie wins.
    FinishMusic trialMusic(unsigned finishMs) const {
        const auto& selection = *chosen;
        if (retro || selection.trial != race::Trial::challenge) return FinishMusic::trial;
        const unsigned ghostMs = selection.ghost       ? selection.ghost->header.finishTime.totalMilliseconds()
                                 : selection.recording ? selection.recording->finishMs
                                                       : 0;
        if (!ghostMs) return FinishMusic::trial;
        return finishMs <= ghostMs ? FinishMusic::ghostWon : FinishMusic::ghostLost;
    }

    // Keep this attempt's exact controls and settings for Retry and Watch Replay, and
    // its time and splits in the session records.
    void finishAttempt(const race::RaceFrame& frame) {
        const auto& selection = *chosen;
        auto run = std::make_shared<trial::Recording>();
        run->driver = selection.driver;
        run->vehicle = selection.vehicle;
        run->costume = selection.costume;
        run->transmission = selection.transmission;
        run->automatic = selection.automatic;
        run->frames = track->playerInputs();
        run->finishMs = frame.racers.front().finishMs;
        run->lapsMs = track->lapTimesMs();
        auto& course = records[{selection.cup, selection.race, selection.variant, selection.engineClass}];
        summary.ms = run->finishMs;
        summary.lapsMs = run->lapsMs;
        summary.newRecord = course.add(run->finishMs, run->lapsMs, run->driver, run->vehicle, retro ? 10 : 5);
        summary.attempt = course.attempts;
        summary.records = course;
        attempt = std::move(run);
        results->finish();
    }

    // Retry races a ghost of the same course and settings: on PAL the attempt just driven,
    // on Retro Rewind its expert ghost while one exists. Watch Replay drives the player's
    // kart from the attempt. A restart keeps this race as it is, ghost and all, and Start
    // Race from a staff ghost races it with the player's own setup.
    race::Selection nextTrial(trial_results::Exit exit) const {
        auto next = *chosen;
        if (exit == trial_results::Exit::restart) return next;
        if (exit == trial_results::Exit::challenge) {
            const auto player = next.player.value_or(race::Setup{next.driver, next.vehicle, next.costume,
                                                                 next.transmission, next.automatic});
            next.driver = player.driver;
            next.vehicle = player.vehicle;
            next.costume = player.costume;
            next.transmission = player.transmission;
            next.automatic = player.automatic;
            next.player.reset();
            next.trial = race::Trial::challenge;
            return next;
        }
        next.ghost = nullptr;
        next.recording = attempt;
        next.trial = exit == trial_results::Exit::replay ? race::Trial::watch : race::Trial::challenge;
        if (exit == trial_results::Exit::retry && retro)
            next.ghost = trial::staffGhost(files, mod, next.cup, next.race, next.variant, next.engineClass);
        if (next.ghost) next.recording = nullptr;
        return next;
    }

    // The finish pages and their exits. True once the race has handed over.
    bool trialStep(Input input, grand_prix::RaceState race) {
        using trial_results::Exit;
        if (const auto action = results->step(input, race); action != grand_prix::Action::none) {
            const auto exit = results->choice();
            // Menus over a moving replay open and close without pausing the race audio.
            const bool watching = chosen->trial == race::Trial::watch;
            const bool overlay = action == grand_prix::Action::pause || action == grand_prix::Action::resume;
            if (action == grand_prix::Action::accept && exit != Exit::none)
                cue = exit == Exit::courses || exit == Exit::characters ? MenuCue::trialMenu : MenuCue::trialRestart;
            else if (!(watching && overlay))
                cue = cupCue(action);
        }
        if (results->raceAudio()) cue = MenuCue::raceGrid;
        const auto exit = results->exit();
        switch (exit) {
            case Exit::none: return false;
            case Exit::retry:
            case Exit::restart:
            case Exit::challenge:
            case Exit::replay: {
                const auto next = nextTrial(exit);
                chosen = next;
                cup = std::make_unique<grand_prix::Flow>(next, retro);
                startRace(next);
                track->advance({});
                raceCues();
                return false;
            }
            case Exit::courses:
            case Exit::characters:
            case Exit::menu:
                // The display already faded to black. Keep that frame until the menu draws.
                results.reset();
                pages.reset();
                track.reset();
                cup.reset();
                if (exit == Exit::menu)
                    title->returnFromRace();
                else
                    title->returnToTrialSetup(exit == Exit::characters);
                return true;
        }
        return false;
    }

    Bytes drawRace(float fraction) {
        overlayFraction = fraction;
        // A held race has no next frame to blend toward.
        return track->render(held() ? 0.f : fraction);
    }
};

void hashFrame(const Startup& game) {
    std::cout << game.tick << '\t';
    if (game.pixels.empty()) {
        std::cout << "0\t0\t-\n";
        return;
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (game.pixels.size() != 608 * 456 * 4 ||
        EVP_Digest(game.pixels.data(), game.pixels.size(), digest, &length, EVP_sha256(), nullptr) != 1 || length != 32)
        throw std::runtime_error("Could not hash display");
    constexpr char hex[] = "0123456789abcdef";
    std::cout << "608\t456\t";
    for (unsigned i = 0; i < length; ++i) std::cout << hex[digest[i] >> 4] << hex[digest[i] & 15];
    std::cout << '\n';
}

void check(bool ok) {
    if (!ok) throw std::runtime_error(SDL_GetError());
}
struct Sound {
    struct Device {
        bool ready = SDL_InitSubSystem(SDL_INIT_AUDIO);
        ~Device() {
            if (ready) SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    } device;
    std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> stream{nullptr, SDL_DestroyAudioStream};
    MenuAudio audio;

    explicit Sound(const Startup& game) : audio(game.makeAudio()) {
        const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, 32000};
        if (device.ready)
            stream.reset(SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr));
        if (!stream) {
            std::cerr << "Audio unavailable, continuing silently. " << SDL_GetError() << '\n';
            return;
        }
        check(SDL_ResumeAudioStreamDevice(stream.get()));
    }
    void advance(const Startup& game) {
        if (!stream) return;
        auto pcm = game.audioStep(audio);
        if (!pcm.empty()) check(SDL_PutAudioStreamData(stream.get(), pcm.data(), int(pcm.size_bytes())));
    }
};

void show(Startup& game, unsigned limit, const Script& script, std::optional<unsigned> fps) {
    Presentation window(game.retro ? "Retro Rewind" : "Mario Kart Wii", fps);
    Sound sound(game);
    game.interpolate = fps.has_value();
    Bytes extra;
    auto stats = window.run(
        limit,
        [&](LiveControls controls) {
            game.advance(script.apply(game.tick + 1, controls.input));
            sound.advance(game);
            return !game.done();
        },
        [&](float fraction) -> Presentation::Pixels {
            if (!fraction) return game.pixels;
            extra = game.motion(fraction);
            return extra;
        });
    stats.report(std::cerr);
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc < 3)
        throw std::invalid_argument(
            "startup FILES MOD_OR_DASH [--hash|--show COUNT OPENING TITLE] [--press START[-END]:CONTROL] [--wav PATH] "
            "[--fresh|--saved] [--fps native|auto|HZ]");
    const Path mod = std::string_view(argv[2]) == "-" ? Path{} : Path(argv[2]);
    unsigned count = 0;
    std::optional<unsigned> fps{165};
    bool hashes = false, existing = !mod.empty();
    Path wav;
    Script script;
    for (int i = 3; i < argc; ++i) {
        std::string_view flag = argv[i];
        if ((flag == "--hash" || flag == "--show") && !count && i + 3 < argc) {
            hashes = flag == "--hash";
            count = number(argv[++i]);
            if (!count) throw std::invalid_argument("Frame count must be positive");
            script.confirm(number(argv[++i]));
            script.confirm(number(argv[++i]));
        } else if (flag == "--fps" && i + 1 < argc) {
            const std::string_view rate = argv[++i];
            if (rate == "native")
                fps.reset();
            else if (rate == "auto")
                fps = 0;
            else {
                fps = number(rate);
                if (!*fps) throw std::invalid_argument("Frame rate must be positive");
            }
        } else if (flag == "--press" && i + 1 < argc)
            script.add(argv[++i]);
        else if (flag == "--wav" && i + 1 < argc && wav.empty())
            wav = argv[++i];
        else if (flag == "--fresh" || flag == "--saved")
            existing = flag == "--saved";
        else
            throw std::invalid_argument("Unknown or incomplete argument " + std::string(flag));
    }
    if (!wav.empty() && !hashes) throw std::invalid_argument("--wav needs --hash");
    Startup game(argv[1], mod, existing);
    if (hashes) {
        std::optional<MenuAudio> audio;
        std::unique_ptr<WaveWriter> output;
        if (!wav.empty()) {
            audio.emplace(game.makeAudio());
            output = std::make_unique<WaveWriter>(wav);
        }
        std::cout << "retrace\twidth\theight\trgba_sha256\n";
        while (game.tick < count && !game.done()) {
            game.advance(script.apply(game.tick + 1));
            if (game.done() && !game.track) break;
            hashFrame(game);
            if (output) output->append(game.audioStep(*audio));
        }
        if (output) output->finish();
        std::cout.flush();
        if (!std::cout || game.tick != count || (game.done() && !game.track))
            throw std::runtime_error("Requested range exceeds recovered pages or output failed at display " +
                                     std::to_string(game.tick));
    } else
        show(game, count, script, fps);
    if (game.done())
        std::cerr << "End of the recovered route before section 0x" << std::hex << game.title->nextSection << "\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
