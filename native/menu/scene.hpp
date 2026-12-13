#pragma once

#include "art/title_renderer.hpp"
#include "audio/startup_audio.hpp"
#include "logic/create_flow.hpp"
#include "logic/engine_logic.hpp"
#include "logic/single_logic.hpp"
#include "logic/driver_logic.hpp"
#include "logic/kart_logic.hpp"
#include "logic/cup_logic.hpp"
#include "logic/mod_settings.hpp"
#include "race/race_scene.hpp"
#include "driver/driver_motion.hpp"
#include "logic/options_flow.hpp"
#include "logic/top_logic.hpp"
#include "logic/trial_logic.hpp"
#include "menu_draw.hpp"
#include "menu_resources.hpp"
#include "prompt/fonts/font.hpp"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace native::menu {

using port::license::Input;
enum class Screen {
    title, select, confirm, menu, picker, confirmGuest, saved, notice, options, settings, modes, classes, drivers, vehicles, transmission, drift, cups, trial, modSettings, background, end
};

struct Display {
    Screen page = Screen::title;
    PageFrame frame;
    int titleExit = -1;
    int section = -1;
    unsigned players{1},slot{},guest{};
    Section backdrop{Section::title};
    unsigned sectionAge{},creationAge{};
    std::uint8_t black{};
    int model{}, helpId{},driver{},vehicle{-1};
    driver::State pose;
    port::driver::CostumeChoices costumes{};
    unsigned costume{};
    std::array<int,12> vehicleIds{};
    unsigned vehicleRows{}, vehicleColumns{};
    bool mirror{};
    std::optional<PageFrame> help;
    std::optional<port::cup::Flow> cup;
    // Time Trials course, version and ghost pages, with the chosen ghost's time.
    std::optional<port::trial::Flow> trial;
    unsigned ghostMs{};
    std::array<int,4> choices{};
    unsigned choiceCount{};
    bool showSwitch{};
    // Retro Rewind settings state for Screen::modSettings, and the menu color applied to other pages.
    std::optional<port::mod_settings::Flow> modSettings;
    unsigned palette{};
};

// Time Trials look up course versions and recorded ghosts in the edition's files.
struct TrialCatalog {
    std::function<unsigned(unsigned cup, unsigned race)> variants;
    std::function<std::shared_ptr<const rkg::Ghost>(unsigned cup, unsigned race, unsigned variant,
                                                    unsigned engineClass)>
        ghost;
};

class MenuFlow {
public:
    MenuFlow(bool retro, bool existingPlayer);
    void setTrialCatalog(TrialCatalog catalog) { trialCatalog = std::move(catalog); }
    Display step(Input input, bool firstConfirmation);
    MenuCue sound() const { return cue; }
    bool started() const { return running; }
    const Display& nextDisplay() const { return delayed[next]; }
    std::optional<race::Selection> raceSelection() const;
    // Enter the main menu after a Grand Prix ends or is quit.
    void returnFromRace();
    // Enter cup choice, or driver choice, again after a Time Trial with the same setup.
    void returnToTrialSetup(bool character);
    unsigned driverId() const { return single ? unsigned(single->drivers.driver) : 0; }

private:
    struct SinglePlayer {
        explicit SinglePlayer(bool retro):modes(retro),classes(retro),drivers(retro),karts(retro),drift(retro),cups(retro){}
        port::single::Flow modes;
        port::engine::Flow classes;
        port::single::RaceSetup race;
        port::driver::Flow drivers;
        port::kart::Flow karts;
        port::kart::DriftFlow drift;
        port::cup::Flow cups;
        std::optional<port::trial::Flow> trial;
        // Recorded ghosts of the chosen cup by race and track version.
        std::array<std::vector<std::shared_ptr<const rkg::Ghost>>, 4> ghosts;
        driver::State pose;
        int vehicle{-1};
        Screen page{Screen::background};
        int age{},exitAge{-1},destination{-1};
        unsigned loading{},sectionAge{};
    };

    port::license::Flow licenses;
    port::top::Flow top;
    std::optional<port::create::Flow> creation;
    std::optional<port::options::Flow> options;
    std::optional<SinglePlayer> single;
    struct Settings {
        unsigned transmission{1}, drift{2};
        port::driver::CostumeChoices costumes{};
    };
    std::array<Settings,4> preferences{};
    // Retro Rewind preferences live for the whole session in memory only.
    port::mod_settings::Flow modSettings;
    TrialCatalog trialCatalog;
    bool sectionLoaded{};
    std::array<unsigned,4> guests{};
    unsigned slot{}, players{1};
    PageFrame frame;
    Input previousInput{};
    bool running{}, backSound{};
    int titleAge{-1}, leaveAt{-1}, entryAge{-1};
    MenuCue cue{};
    // One retrace between simulation and submission, one from submission to display.
    std::array<Display,2> delayed{};
    unsigned next{};

    void move(int focus,int subfocus);
    void request(bool back, unsigned delay);
    void update(Input);
    void advanceFrame();
    void updateCreation(Input input);
    void updateOptions(Input input);
    void updateSingle(Input input);
    void enterModSettings(port::mod_settings::Origin origin);
    void updateModSettings(Input input);
    void enterModes(bool backwards, bool fromSettings = false);
    void enterClasses(bool backwards);
    void enterDrivers(bool backwards, Input input);
    void updateDrivers(Input);
    void enterVehicles(bool backwards);
    void enterHandling(bool transmission, bool backwards);
    void enterCups();
    void updateVehicles(Input);
    void updateHandling(Input);
    void updateCups(Input);
    void enterTrial();
    void updateTrial(Input);
    void presentSingle(Display&) const;
    void returnToTitle(bool menu, bool backwards);
    Display present() const;
};

class MenuScene {
public:
    MenuScene(const std::filesystem::path& files, const std::filesystem::path& mod,
              const MenuResources& resources, const Font& normal, bool existingPlayer, TitleRenderer& background);
    ~MenuScene();
    void draw(const Display& display);
    void drawModel(const Display& display);
private:
    struct Data;
    std::unique_ptr<Data> data;
};
}  // namespace native::menu
