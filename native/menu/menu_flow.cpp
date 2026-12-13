#include "scene.hpp"
#include "menu_movie.hpp"
#include "race/rkg.hpp"
#include "series.hpp"

#include <algorithm>
#include <utility>

namespace native::menu {
namespace {
using port::license::Action;
using port::license::Page;
using CreatePage=port::create::Page;
using CreateAction=port::create::Action;
using port::license::Phase;
using port::license::Slot;
using TopAction=port::top::Action;
using SettingsOrigin=port::mod_settings::Origin;
constexpr int settingsPage=int(port::mod_settings::Page::grid);
// A confirmed VS or Battle select or rules button flashes this long before the page's controls
// and title leave (battle pal-change f1575: the rules page is whole 23 ticks after OK). The page
// change ticks are the flows' own.
constexpr unsigned seriesFlash=30;

void showModSettings(Display& d,const port::mod_settings::Flow& flow) {
    d.page=Screen::modSettings;
    d.frame={};
    d.frame.tick=flow.elapsed;
    d.frame.focus=int(flow.focus);
    d.frame.backward=flow.backPressed;
    d.modSettings=flow;
}
}

MenuFlow::MenuFlow(bool retro, bool existingPlayer) : top(retro), seriesCourses(series::catalog(retro)) {
    if (existingPlayer) licenses.slots[0]=Slot::ready;
}

void MenuFlow::move(int focus,int subfocus) {
    frame.previous=std::exchange(frame.focus,focus);
    frame.previousSubfocus=std::exchange(frame.subfocus,subfocus);
    frame.previousScroll=frame.sinceMove<0 ? int(frame.tick) : 30+frame.sinceMove;
    frame.sinceMove=0;
    if(unsigned(focus)<frame.sinceFocus.size()) frame.sinceFocus[focus]=0;
    cue=MenuCue::move;
}

void MenuFlow::request(bool back, unsigned delay) {
    frame.backward=back;
    leaveAt=int(frame.tick)+int(delay)+3;
    if (back) backSound=true;
    else frame.sinceClick=0;
}

void MenuFlow::advanceFrame() {
    if (entryAge>=0 && ++entryAge>=22) entryAge=-1;
    if (titleAge>=0) ++titleAge;
    ++frame.tick;
    auto advance=[](int& age) { if(age>=0) ++age; };
    advance(frame.sinceMove);
    advance(frame.sinceClick);
    for(auto& age:frame.sinceFocus) advance(age);
    if(leaveAt>=0 && int(frame.tick)>=leaveAt) frame.sinceLeave=int(frame.tick)-leaveAt;

}

void MenuFlow::update(Input input) {
    advanceFrame();
    if(creation) return updateCreation(input);
    if(options) return updateOptions(input);
    if(single) return updateSingle(input);
    // The next Options or Single Player visit loads its section again.
    sectionLoaded=true;
    auto previous=licenses.page;
    const bool hold=previous==Page::menu || (previous==Page::select && frame.enteringBackward &&
                    entryAge>=0 && frame.tick<22);
    const auto action=licenses.step(hold ? Input{} : input);
    if(hold && previous==Page::select) licenses.buttons.lock();
    if(previous!=licenses.page) {
        frame={};
        frame.enteringBackward=licenses.reverse;
        leaveAt=-1;
        titleAge=-1;
        if (licenses.page==Page::select) frame.focus=int(licenses.focus);
        if (licenses.page==Page::menu) top.enter();
    }
    if(previous==Page::menu && licenses.page==Page::menu) {
        auto decision=top.step(input);
        switch(decision) {
        case TopAction::focus: move(top.panel(),top.subButton()); break;
        case TopAction::back:
            licenses.request({Page::select,-1,true});
            request(true,0);
            backSound=false;
            cue=MenuCue::cancel;
            break;
        case TopAction::single:
        case TopAction::multi:
        case TopAction::settings:
            players=top.target.players;
            licenses.request({Page::none,top.target.section,false,top.target.delay});
            request(false,top.target.delay);
            if(decision==TopAction::single) {
                single.emplace(top.retro);
                single->drivers.choices=preferences.at(slot).costumes;
                single->groups.group=port::battle::firstStage(top.retro,battleStages)/race::battleGroupSize(top.retro);
                cue=MenuCue::single;
            } else if(decision==TopAction::settings) {
                options.emplace(top.retro).begin(port::options::Menu::license);
                cue=MenuCue::settings;
            } else cue=MenuCue::multi;
            break;
        case TopAction::blocked:
        case TopAction::none: break;
        }
    }
    switch(action) {
    case Action::titleConfirm: titleAge=0; cue=MenuCue::title; break;
    case Action::focus: move(int(licenses.focus),0); break;
    case Action::select:
        slot=unsigned(licenses.focus);
        request(false,licenses.target.delay);
        cue=licenses.slots.at(slot)==Slot::empty ? MenuCue::empty : MenuCue::occupied;
        break;
    case Action::accept:
        if(licenses.target.section==0x45) creation.emplace().begin(slot);
        request(false,licenses.target.delay);
        cue=MenuCue::create;
        break;
    case Action::settings:
        options.emplace(top.retro).begin(port::options::Menu::options);
        request(false,licenses.target.delay);
        cue=MenuCue::options;
        break;
    case Action::cancel: request(true,0);backSound=false;cue=MenuCue::cancel;break;
    case Action::back: request(true,0);break;
    case Action::notice:
    case Action::none: break;
    }
}

Display MenuFlow::step(Input input,bool firstConfirmation) {
    cue=std::exchange(backSound,false) ? MenuCue::back : MenuCue::none;
    if(!running) {
        if(!firstConfirmation) return {};
        running=true;
        licenses.fromTitle();
        titleAge=0;
        cue=MenuCue::title;
    } else update(input);

    previousInput=input;
    auto visible=std::exchange(delayed[next],present());
    next^=1;
    return visible;
}

void MenuFlow::returnToTitle(bool menu, bool backwards) {
    frame={};
    leaveAt=titleAge=-1;
    entryAge=0;
    frame.enteringBackward=backwards;
    licenses.enter(menu ? Page::menu : Page::select,backwards);
    if(menu) {
        top.enter(-1,backwards);
        frame.movieStart=1;
        frame.focus=top.panel();
    } else {
        frame.focus=int(licenses.focus);
    }
}

void MenuFlow::returnFromRace() {
    single.reset();
    returnToTitle(true,false);
    cue=MenuCue::none;
    // Neither delayed display may still show the race handoff.
    delayed.fill(present());
}

void MenuFlow::returnToTrialSetup(bool character) {
    auto& s=*single;
    s.trial.reset();
    s.exitAge=s.destination=-1;
    s.sectionAge=0;
    cue=MenuCue::none;
    if(character) {
        s.pose={driver::Phase::idle,1};
        enterDrivers(false,Input{});
    } else enterCups();
    delayed.fill(present());
}

void MenuFlow::updateCreation(Input input) {
    auto& flow=*creation;
    if(!licenses.finished()) licenses.step({});
    const auto previous=flow.page;
    auto action=flow.step(input);
    if(flow.finished()) {
        returnToTitle(flow.page==CreatePage::menu,flow.reverse);
        creation.reset();
        return;
    }
    if(flow.page!=previous) {
        frame={};
        leaveAt=-1;
        frame.enteringBackward=flow.reverse;
    }
    if(flow.page==CreatePage::loading) return;
    frame.tick=flow.elapsed;
    frame.focus=int(flow.focus);
    frame.subfocus=int(flow.tab);
    frame.backward=flow.phase==Phase::leaving || (flow.phase==Phase::active && flow.pending)
                  ? flow.reverse : false;
    frame.sinceLeave=flow.phase==Phase::leaving ? std::max(-1,int(flow.frame)-int(flow.delay)-2) : -1;
    switch(action) {
    case CreateAction::focus: cue=MenuCue::move;break;
    case CreateAction::tab: frame.sinceClick=0;cue=MenuCue::tab;break;
    case CreateAction::select: frame.sinceClick=0;cue=MenuCue::guest;break;
    case CreateAction::confirm: frame.sinceClick=0;cue=MenuCue::accept;break;
    case CreateAction::back: cue=MenuCue::cancel;break;
    case CreateAction::dismiss: cue=previous==CreatePage::saved ? MenuCue::saved : MenuCue::finish;break;
    case CreateAction::created:
        licenses.slots.at(flow.slot)=Slot::ready;
        guests.at(flow.slot)=flow.guest;
        break;
    case CreateAction::page:
    case CreateAction::none: break;
    }
}

Display MenuFlow::present() const {
    Display d;
    d.frame=frame;
    d.slot=slot;
    d.players=players;
    d.guest=guests.at(slot);
    d.palette=modSettings.settings.selector[1][1];
    if(entryAge>=0) d.black=port::create::entryFade(entryAge);
    if(single) {
        presentSingle(d);
        return d;
    }
    if(options) {
        const auto& flow=*options;
        d.black=flow.fade;
        if(flow.age>=port::options::loadTime(flow.menu)) {
            d.sectionAge=flow.sectionAge();
            d.backdrop=flow.menu==port::options::Menu::options ? Section::options : Section::licenseSettings;
            using Op=port::options::Page;
            if(flow.page==Op::options) {
                d.page=Screen::options;
                // A fast return from the settings shows the Options page at rest after its first draw.
                if(flow.reverse && modSettings.fast() && d.frame.tick) d.frame.tick=std::max(d.frame.tick,21u);
            } else if(flow.page==Op::license) d.page=Screen::settings;
            else if(!modSettings.finished()) showModSettings(d,modSettings);
            else if(flow.page==Op::handoff) {d.page=Screen::end;d.section=flow.target.page;}
            else d.page=Screen::background;
            return d;
        }
        if(licenses.finished()) {d.page=Screen::background;return d;}
    }
    if(creation) {
        const auto& flow=*creation;
        d.black=flow.fade;
        d.creationAge=flow.creationAge;
        if(flow.creationAge>=58) {
            d.sectionAge=flow.creationAge-58;
            d.backdrop=Section::creation;
            switch(flow.page) {
            case CreatePage::pick:d.page=Screen::picker;break;
            case CreatePage::confirm:d.page=Screen::confirmGuest;break;
            case CreatePage::saved:d.page=Screen::saved;break;
            case CreatePage::notice:d.page=Screen::notice;break;
            default:d.page=Screen::background;break;
            }
            return d;
        }
        if(licenses.finished()) {
            d.page=Screen::background;
            return d;
        }
    }
    if(licenses.finished()) {
        d.page=Screen::end;
        d.section=licenses.target.section;
        return d;
    }
    switch(licenses.page) {
    case Page::title:
        if(titleAge>=2) d.titleExit=titleAge-2;
        break;
    case Page::select:d.page=Screen::select;break;
    case Page::confirm:d.page=Screen::confirm;break;
    case Page::menu:d.page=Screen::menu;break;
    default:d.page=Screen::end;d.section=int(licenses.page);break;
    }
    return d;
}

}  // namespace native::menu

namespace native::menu {

void MenuFlow::updateOptions(Input input) {
    auto& flow=*options;
    if(!licenses.finished()) licenses.step({});
    if(!modSettings.finished()) {
        // The Options section clock keeps running under the settings pages.
        ++flow.age;
        updateModSettings(input);
        if(!modSettings.finished()) return;
        flow.resume(flow.sectionAge(),3,modSettings.fast());
        frame={};
        leaveAt=-1;
        frame.focus=int(flow.focus);
        frame.enteringBackward=true;
        return;
    }
    auto action=flow.step(input);
    if(flow.finished()) {
        using Op=port::options::Page;
        if(flow.page==Op::handoff) {
            if(flow.target.page==settingsPage) enterModSettings(SettingsOrigin::options);
            return;
        }
        const bool menu=flow.page==Op::menu;
        returnToTitle(menu,true);
        if(menu) top.enter(7,true);
        else licenses.focus=port::license::Focus::settings;
        frame.focus=4;
        options.reset();
        return;
    }
    using OpAction=port::options::Action;
    switch(action) {
    case OpAction::page:
        frame={};
        leaveAt=-1;
        break;
    case OpAction::focus: move(flow.focus,0);break;
    case OpAction::select: request(false,flow.target.delay); cue=MenuCue::accept;break;
    case OpAction::back: request(true,0);backSound=false;cue=MenuCue::cancel;break;
    case OpAction::blocked:
    case OpAction::none:break;
    }
}

void MenuFlow::enterModSettings(SettingsOrigin origin) {
    modSettings.enter(origin,std::exchange(sectionLoaded,false));
    if(single) single->page=Screen::modSettings;
    frame={};
    leaveAt=-1;
}

void MenuFlow::updateModSettings(Input input) {
    using SettingsAction=port::mod_settings::Action;
    using SettingsPage=port::mod_settings::Page;
    const bool detail=modSettings.page==SettingsPage::detail;
    const bool radio=detail && modSettings.focus>=3 && modSettings.focus<=8;
    const bool selector=detail && modSettings.focus>=9 && modSettings.focus<=10;
    switch(modSettings.step(input)) {
    case SettingsAction::focus: cue=MenuCue::move;break;
    case SettingsAction::tab: cue=MenuCue::modTab;break;
    case SettingsAction::change:
        if(radio) cue=MenuCue::radio;
        else if(selector) cue=MenuCue::move;
        else cue=MenuCue::accept;
        break;
    case SettingsAction::select:
    case SettingsAction::save:
        cue=MenuCue::accept;
        break;
    case SettingsAction::back:
        // Backing out of Items is silent.
        if(modSettings.reverse) cue=MenuCue::modExit;
        else if(detail) cue=MenuCue::modBack;
        break;
    case SettingsAction::page:
    case SettingsAction::blocked:
    case SettingsAction::none:break;
    }
    if(modSettings.page==SettingsPage::grid && modSettings.phase==Phase::active && modSettings.frame==0)
        cue=MenuCue::modGrid;
}

void MenuFlow::enterModes(bool backwards, bool fromSettings) {
    auto& s=*single;
    s.page=Screen::modes;
    if(!backwards) s.pose.tick=1;
    s.modes.enter(backwards ? s.modes.button : 0,backwards,fromSettings && modSettings.fast());
    leaveAt=-1;
    frame={};
    frame.focus=s.modes.button;
    frame.enteringBackward=backwards;
    frame.movieStart=ButtonMovie::firstTick(MoviePage::single,backwards,fromSettings,top.retro);
}

void MenuFlow::enterClasses(bool backwards) {
    auto& s=*single;
    s.page=Screen::classes;
    s.classes.enter(-1,backwards);
    leaveAt=-1;
    frame={};
    frame.focus=s.classes.button;
    frame.enteringBackward=backwards;
    frame.movieStart=ButtonMovie::firstTick(MoviePage::engineClass,backwards);
}

void MenuFlow::updateSingle(Input input) {
    auto& s=*single;
    ++s.age;
    if(s.exitAge>=0) ++s.exitAge;
    if(!licenses.finished()) licenses.step({});
    if(!licenses.finished()) return;
    if(s.page==Screen::background && s.exitAge<0) {
        if(s.loading++==port::single::loadFromTop) enterModes(false);
        return;
    }
    ++s.sectionAge;
    ++s.pose.tick;
    if(s.page==Screen::background) {
        if(s.loading++==port::single::loadToTop) {
            returnToTitle(true,true);
            single.reset();
        }
        return;
    }
    if(s.page==Screen::modSettings) {
        updateModSettings(input);
        if(modSettings.finished()) enterModes(true,true);
        return;
    }
    if(s.page==Screen::modes) {
        auto& flow=s.modes;
        using ModeAction=port::single::Action;
        switch(flow.step(input)) {
        case ModeAction::focus: move(flow.button,0);break;
        case ModeAction::back:
            request(true,0);
            s.exitAge=0;
            backSound=false;
            cue=MenuCue::cancel;
            break;
        case ModeAction::choose:
            request(false,flow.target.delay);
            port::single::apply(flow.target,s.race);
            cue=(flow.button==1 || flow.button==4) ? MenuCue::timeTrial : MenuCue::mode;
            break;
        case ModeAction::settings:
            request(false,flow.target.delay);
            port::single::apply(flow.target,s.race);
            cue=MenuCue::modEnter;
            break;
        case ModeAction::notice:
        case ModeAction::none: break;
        }
        if(flow.finished()) {
            if(flow.target.backward) {
                s.page=Screen::background;
                s.loading=1;
            } else if(flow.target.page==port::engine::pageId) enterClasses(false);
            else if(flow.target.page==port::driver::pageId) enterDrivers(false,input);
            else if(flow.target.mode==port::single::Mode::versus || flow.target.mode==port::single::Mode::battle)
                enterSelect(false,port::series::Button::first);
            else if(flow.target.page==settingsPage) enterModSettings(SettingsOrigin::single);
            else {
                s.page=Screen::end;
                s.destination=flow.target.page;
            }
        }
        return;
    }
    if(s.page==Screen::drivers) return updateDrivers(input);
    if(s.page==Screen::vehicles) return updateVehicles(input);
    if(s.page==Screen::transmission || s.page==Screen::drift) return updateHandling(input);
    if(s.page==Screen::cups) return updateCups(input);
    if(s.page==Screen::trial || s.page==Screen::seriesCourse || s.page==Screen::battleStage) return updateTrial(input);
    if(s.page==Screen::versusSelect || s.page==Screen::battleGame) return updateSelect(input);
    if(s.page==Screen::seriesRules || s.page==Screen::battleRules) return updateRules(input);
    if(s.page==Screen::teams) return updateTeams(input);
    if(s.page==Screen::battleGroup) return updateBattleGroups(input);
    if(s.page==Screen::classes) {
        auto& flow=s.classes;
        using ClassAction=port::engine::Action;
        switch(flow.step(input,input.plus)) {
        case ClassAction::focus: move(flow.button,0);break;
        case ClassAction::back: request(true,0);backSound=false;cue=MenuCue::cancel;break;
        case ClassAction::choose:
            request(false,flow.target.delay);
            cue=MenuCue::engineClass;
            s.race.engineClass=flow.race.engineClass;
            break;
        case ClassAction::change:
        case ClassAction::none:break;
        }
        if(flow.finished()) {
            if(flow.target.backward) enterModes(true);
            else if(flow.target.page==port::driver::pageId) enterDrivers(false,input);
            else {
                s.page=Screen::end;
                s.destination=flow.target.page;
            }
        }
    }
}

void MenuFlow::enterDrivers(bool backwards, Input input) {
    auto& s=*single;
    s.page=Screen::drivers;
    s.drivers.enter(-1,backwards,input,previousInput);
    s.vehicle=-1;
    if(backwards) s.pose={driver::Phase::idle,1};
    leaveAt=-1;
    frame={};
    frame.focus=s.drivers.button;
    frame.enteringBackward=backwards;
}

void MenuFlow::updateDrivers(Input input) {
    auto& s=*single;
    auto& flow=s.drivers;
    using Choice=port::driver::Action;
    auto action=flow.step(input);
    preferences.at(slot).costumes=flow.choices;
    switch(action) {
    case Choice::focus:
        move(flow.button,0);
        s.pose={driver::Phase::idle,1};
        break;
    case Choice::costume:
        s.pose={driver::Phase::idle,1};
        cue=MenuCue::move;
        break;
    case Choice::back: request(true,0);backSound=false;cue=MenuCue::cancel;break;
    case Choice::choose:
        request(false,flow.target.delay);
        cue=MenuCue::driver;
        s.pose={driver::Phase::confirm,0,s.pose.tick};
        break;
    case Choice::none:break;
    }
    if(!flow.finished()) return;
    if(flow.target.backward) {
        if(versus() || battle()) enterSelect(true,selectPage().chosen);
        else if(s.modes.target.page==port::driver::pageId) enterModes(true);
        else enterClasses(true);
    } else if(checkTeams()) enterTeams(false);
    else enterVehicles(false);
}

void MenuFlow::enterVehicles(bool backwards) {
    auto& s=*single;
    s.page=Screen::vehicles;
    const auto restriction=s.race.mode==0 ? s.classes.race.vehicles
                          : versus() ? s.rules.rules.vehicles
                          : battle() ? s.battleRules.rules.vehicles : port::engine::Vehicles::both;
    s.karts.enter(s.drivers.driver,restriction,-1,backwards);
    s.vehicle=s.karts.vehicle();
    if(!backwards) s.pose={driver::Phase::ride,0};
    else s.pose.chosenAt=-1;
    frame={};
    leaveAt=-1;
    frame.focus=s.karts.button;
    frame.enteringBackward=backwards;
}

void MenuFlow::enterHandling(bool transmission, bool backwards) {
    auto& s=*single;
    auto& settings=preferences.at(slot);
    s.page=transmission ? Screen::transmission : Screen::drift;
    s.drift.enter(transmission ? settings.transmission : settings.drift,backwards,transmission);
    frame={};
    leaveAt=-1;
    frame.focus=s.drift.button;
    frame.enteringBackward=backwards;
    frame.movieStart=ButtonMovie::firstTick(transmission ? MoviePage::transmission : MoviePage::drift,
                                            backwards,false,top.retro);
}

void MenuFlow::enterCups() {
    auto& s=*single;
    s.page=Screen::cups;
    const bool mirror=s.race.mode==0 && (s.classes.race.flags&1);
    const unsigned speed=versus() ? port::series::classOption(top.retro,s.rules.rules.engineClass).engineClass
                                  : s.race.engineClass;
    s.cups.enter(-1,mirror ? 3u : speed);
    frame={};
    leaveAt=-1;
    frame.focus=s.cups.focus;
    frame.movieStart=ButtonMovie::firstTick(MoviePage::cup,false,false,top.retro);
}

void MenuFlow::updateVehicles(Input input) {
    auto& s=*single;
    auto& flow=s.karts;
    using Choice=port::kart::Action;
    switch(flow.step(input)) {
    case Choice::focus:
        move(flow.button,0);
        if(driver::rideFamily(s.vehicle)!=driver::rideFamily(flow.vehicle()))
            s.pose.rideAt=s.pose.tick;
        s.pose.vehicleAt=s.pose.tick;
        s.vehicle=flow.vehicle();
        break;
    case Choice::choose:
        request(false,flow.target.delay);
        s.pose.chosenAt=int(s.pose.tick);
        cue=MenuCue::vehicle;
        break;
    case Choice::back:
        request(true,0);
        backSound=false;
        cue=MenuCue::cancel;
        break;
    case Choice::help:
    case Choice::dismiss:
    case Choice::none:break;
    }
    if(!flow.finished()) return;
    if(!flow.target.backward) enterHandling(flow.target.page==port::kart::transmissionPage,false);
    else if(checkTeams()) enterTeams(true);
    else enterDrivers(true,input);
}

void MenuFlow::updateHandling(Input input) {
    auto& s=*single;
    auto& flow=s.drift;
    auto& settings=preferences.at(slot);
    using Choice=port::kart::Action;
    switch(flow.step(input)) {
    case Choice::focus:move(flow.button,0);break;
    case Choice::choose:
        request(false,flow.target.delay);
        if(flow.transmission) settings.transmission=flow.target.setting;
        else settings.drift=flow.target.setting;
        cue=flow.transmission ? MenuCue::transmission : MenuCue::drift;
        break;
    case Choice::help:
        frame.sinceClick=0;
        cue=MenuCue::accept;
        break;
    case Choice::dismiss:
        frame.sinceClick=-1;
        cue=MenuCue::cancel;
        break;
    case Choice::back:
        request(true,0);
        backSound=false;
        cue=MenuCue::cancel;
        break;
    case Choice::none:break;
    }
    if(!flow.finished()) return;
    if(flow.target.page==port::kart::pageId) enterVehicles(true);
    else if(flow.target.page==port::kart::cupPage && battle()) enterBattleGroups(false);
    else if(flow.target.page==port::kart::cupPage) enterCups();
    else enterHandling(flow.target.page==port::kart::transmissionPage,flow.target.backward);
}

void MenuFlow::updateCups(Input input) {
    auto& s=*single;
    auto& flow=s.cups;
    using Choice=port::cup::Action;
    switch(flow.step(input)) {
    case Choice::focus:
    case Choice::scroll:cue=MenuCue::move;break;
    case Choice::choose:
        if(s.race.mode==2 || versus()) {
            cue=MenuCue::trialAccept;
            if(versus()) enterSeriesCourse();
            else enterTrial();
        } else cue=MenuCue::cup;
        break;
    case Choice::accept:cue=MenuCue::startRace;break;
    case Choice::back:
        cue=MenuCue::cancel;
        // Back from a later race's cups leaves the series, fading out to the main menu.
        if(s.seriesNext) s.exitAge=0;
        break;
    case Choice::cancel:cue=MenuCue::cancel;break;
    case Choice::intro:
        s.page=Screen::end;
        s.destination=flow.target.section;
        break;
    case Choice::load:
    case Choice::scene:
    case Choice::none:break;
    }
    if(!flow.finished() || !flow.target.backward) return;
    if(s.seriesNext) {
        s.page=Screen::background;
        s.loading=1;
    } else enterHandling(false,true);
}

void MenuFlow::lookupVariants(port::trial::Flow& flow) const {
    for(unsigned race=0;race<4;++race) {
        const unsigned variants=trialCatalog.variants ? std::max(1u,trialCatalog.variants(flow.cup,race)) : 1u;
        flow.variants[race]=std::min(variants,16u);
    }
}

void MenuFlow::enterTrial() {
    auto& s=*single;
    const auto cup=unsigned(s.cups.target.cup);
    auto& flow=s.trial.emplace(top.retro,cup);
    lookupVariants(flow);
    for(unsigned race=0;race<4;++race) {
        auto& ghosts=s.ghosts[race];
        ghosts.assign(flow.variants[race],nullptr);
        for(unsigned variant=0;variant<ghosts.size();++variant) {
            if(trialCatalog.ghost) ghosts[variant]=trialCatalog.ghost(cup,race,variant,s.race.engineClass);
            if(ghosts[variant]) flow.ghosts[race]|=std::uint16_t(1u<<variant);
        }
    }
    s.page=Screen::trial;
    frame={};
    leaveAt=-1;
}

void MenuFlow::updateTrial(Input input) {
    auto& s=*single;
    using Choice=port::trial::Action;
    switch(s.trial->step(input)) {
    case Choice::focus:cue=MenuCue::move;break;
    case Choice::choose:
    case Choice::open:cue=MenuCue::trialAccept;break;
    case Choice::back:
    case Choice::cancel:cue=MenuCue::trialBack;break;
    case Choice::accept:cue=MenuCue::startRace;break;
    case Choice::cups:
        s.trial.reset();
        if(battle()) enterBattleGroups(true);
        else enterCups();
        return;
    case Choice::none:break;
    }
    if(s.trial->finished()) {
        s.page=Screen::end;
        s.destination=s.trial->section();
    }
}

std::optional<race::Selection> MenuFlow::raceSelection() const {
    if(!single || single->page!=Screen::end) return std::nullopt;
    // Retro Rewind's Thundercloud Type as the Race settings hold it now.
    const unsigned cloudType=top.retro ? modSettings.settings.lookup(0x6a003).value : 0;
    // And its Brake Drift setting.
    const bool brakeDrift=top.retro && modSettings.settings.lookup(0x63000).value==1;
    if(versus() || battle()) {
        auto series=versus() ? seriesSelection() : battleSelection();
        if(series) {
            series->cloudType=cloudType;
            series->brakeDrift=brakeDrift;
        }
        return series;
    }
    const auto& s=*single;
    const bool trial=s.trial && s.trial->finished();
    if(!trial && s.destination!=port::cup::raceSection) return std::nullopt;
    if(s.cups.target.cup<0 || s.drivers.driver<0 || s.vehicle<0) return std::nullopt;
    const auto& settings=preferences.at(slot);
    race::Selection choice;
    choice.cup=unsigned(s.cups.target.cup);
    choice.driver=unsigned(s.drivers.driver);
    choice.costume=s.drivers.costume();
    choice.vehicle=unsigned(s.vehicle);
    choice.engineClass=s.race.engineClass;
    choice.automatic=settings.drift==2;
    choice.transmission=top.retro ? settings.transmission : 0;
    choice.mirror=(s.classes.race.flags&1)!=0;
    choice.mixedVehicles=choice.engineClass<2 && s.classes.race.vehicles==port::engine::Vehicles::both;
    choice.cloudType=cloudType;
    choice.brakeDrift=brakeDrift;
    if(!trial) return choice;
    const auto& flow=*s.trial;
    using Trial=race::Trial;
    using Row=port::trial::Choice;
    choice.race=flow.race;
    choice.variant=flow.variant;
    choice.mirror=choice.mixedVehicles=false;
    choice.trial=flow.choice==Row::challenge ? Trial::challenge : flow.choice==Row::watch ? Trial::watch : Trial::solo;
    if(choice.trial==Trial::solo) return choice;
    choice.ghost=s.ghosts[flow.race].at(flow.variant);
    if(!choice.ghost) return std::nullopt;
    if(choice.trial==Trial::watch) {
        // The replay drives the recorded racer with its own drift mode and transmission.
        // Start Race returns to the player's own choices.
        choice.player=race::Setup{choice.driver,choice.vehicle,choice.costume,choice.transmission,choice.automatic};
        const auto& header=choice.ghost->header;
        choice.driver=header.driverId;
        choice.vehicle=header.vehicleId;
        choice.costume=0;
        choice.automatic=header.automaticDrift;
        choice.transmission=top.retro ? header.transmission() : 0;
    }
    return choice;
}

void MenuFlow::presentSingle(Display& d) const {
    const auto& s=*single;
    if(s.page==Screen::background && s.exitAge<0) {
        d.black=port::single::fadeOut(s.age);
        d.page=licenses.finished() ? Screen::background : Screen::menu;
        return;
    }
    d.page=s.page;
    d.section=s.destination;
    d.backdrop=Section::singlePlayer;
    d.sectionAge=s.sectionAge;
    d.black=s.exitAge<0 ? port::single::fadeIn(s.sectionAge) : port::single::fadeOut(s.exitAge,0);
    d.model=s.modes.button==4 ? 1 : s.modes.button==5 ? 0 : s.modes.button;
    d.driver=s.drivers.driver;
    d.vehicle=s.vehicle;
    d.pose=s.pose;
    d.mirror=s.race.mode==0 && (s.classes.race.flags&1);
    d.costumes=s.drivers.choices;
    d.costume=s.drivers.costume();
    if(s.page==Screen::vehicles) {
        const auto ids=s.karts.vehicleIds();
        std::copy(ids.begin(),ids.end(),d.vehicleIds.begin());
        d.vehicleRows=s.karts.rows();
        d.vehicleColumns=s.karts.columns();
    }
    if(s.page==Screen::drift && s.drift.help()) {
        const auto& flow=s.drift;
        using Phase=port::kart::Phase;
        if(flow.helpPhase!=Phase::entering || !flow.helpPending) {
            auto& dialog=d.help.emplace();
            dialog.tick=flow.helpPhase==Phase::entering ? flow.helpFrame : 11;
            if(flow.helpPhase==Phase::leaving) dialog.sinceLeave=int(flow.helpFrame)-2;
        }
    }
    if(s.page==Screen::trial || s.page==Screen::seriesCourse || s.page==Screen::battleStage) {
        const auto& flow=*s.trial;
        d.trial=flow;
        d.black=std::uint8_t(flow.fadeAlpha());
        if(s.page==Screen::trial && flow.hasGhost())
            d.ghostMs=s.ghosts[flow.race].at(flow.variant)->header.finishTime.totalMilliseconds();
        d.firstStage=flow.cup*race::battleGroupSize(top.retro);
    }
    if(s.page==Screen::cups) {
        d.black=s.cups.fadeAlpha();
        if(s.cups.phase==port::cup::Phase::loading) d.page=Screen::background;
        else d.cup=s.cups;
    }
    d.helpId=s.classes.choiceId(s.classes.footerButton);
    d.choices=s.classes.choices();
    d.choiceCount=s.classes.count();
    d.showSwitch=s.classes.showSwitch();
    if(s.page==Screen::modSettings) showModSettings(d,modSettings);
    if(s.page==Screen::versusSelect || s.page==Screen::battleGame) d.select=versus() ? s.versusSelect : s.battleSelect;
    if(s.page==Screen::seriesRules) d.seriesRules=s.rules;
    if(s.page==Screen::battleRules) d.battleRules=s.battleRules;
    if(s.page==Screen::teams) {
        d.teams=s.teams;
        d.teamColors=versus() || playedBattleRules().teams;
    }
    if(s.page==Screen::battleGroup) d.battleGroup=s.groups;
    if(s.seriesNext) {
        d.seriesRound=true;
        d.teamColors=s.seriesNext->teams;
        d.seriesPoints=s.seriesNext->previousPoints;
        d.battleWins=s.seriesNext->previousWins;
        d.battleTarget=s.battleRules.rules.wins;
    }
}

bool MenuFlow::versus() const { return single && single->race.mode==1; }

bool MenuFlow::battle() const { return single && single->race.mode==3; }

port::battle::Rules MenuFlow::playedBattleRules() const {
    // Retro Rewind's Team Battle setting: 0 Disabled (every racer for themselves), 1 Enabled.
    constexpr unsigned teamBattle=0x68000;
    auto rules=single->battleRules.rules;
    if(top.retro) rules.teams=modSettings.settings.lookup(teamBattle).value!=0;
    return rules;
}

bool MenuFlow::checkTeams() const {
    return (versus() || battle()) && port::series::checkTeams(top.retro,battle(),single->rules.rules.teams);
}

port::series::SelectFlow& MenuFlow::selectPage() { return versus() ? single->versusSelect : single->battleSelect; }

void MenuFlow::enterSelect(bool backwards, port::series::Button at) {
    auto& s=*single;
    s.page=versus() ? Screen::versusSelect : Screen::battleGame;
    selectPage().enter(backwards,at);
    frame={};
    leaveAt=-1;
    frame.focus=int(at);
    frame.enteringBackward=backwards;
}

void MenuFlow::updateSelect(Input input) {
    auto& s=*single;
    auto& flow=selectPage();
    using Choice=port::series::Action;
    switch(flow.step(input)) {
    case Choice::focus:move(flow.focus,0);break;
    // Select page confirms play the confirm sound alone, never the drift page's help popup.
    case Choice::accept:request(false,seriesFlash);cue=MenuCue::trialAccept;break;
    case Choice::back:request(true,0);backSound=false;cue=MenuCue::cancel;break;
    default:break;
    }
    if(!flow.finished()) return;
    using port::series::Button;
    if(flow.backward) return enterModes(true);
    if(flow.chosen==Button::rules) return enterRules();
    const bool second=flow.chosen==Button::second;
    if(versus()) s.rules.rules.teams=second;
    else s.game=second ? port::battle::Game::coin : port::battle::Game::balloon;
    enterDrivers(false,input);
}

void MenuFlow::enterRules() {
    auto& s=*single;
    if(versus()) {
        s.page=Screen::seriesRules;
        s.rules.enter();
    } else {
        s.page=Screen::battleRules;
        s.battleRules.enter();
    }
    frame={};
    leaveAt=-1;
}

void MenuFlow::updateRules(Input input) {
    auto& s=*single;
    using Choice=port::series::Action;
    const auto action=versus() ? s.rules.step(input) : s.battleRules.step(input);
    switch(action) {
    case Choice::focus:
    case Choice::change:
    case Choice::next:cue=MenuCue::move;break;
    case Choice::select:cue=MenuCue::radio;break;
    case Choice::accept:request(false,seriesFlash);cue=MenuCue::accept;break;
    case Choice::back:request(true,0);backSound=false;cue=MenuCue::cancel;break;
    case Choice::none:break;
    }
    // OK and Back both return to the select page with Rules in focus.
    if(versus() ? s.rules.finished() : s.battleRules.finished()) enterSelect(true,port::series::Button::rules);
}

void MenuFlow::enterTeams(bool backwards) {
    auto& s=*single;
    s.page=Screen::teams;
    s.teams.enter(backwards);
    frame={};
    leaveAt=-1;
    frame.enteringBackward=backwards;
}

void MenuFlow::updateTeams(Input input) {
    auto& s=*single;
    using Choice=port::series::Action;
    switch(s.teams.step(input)) {
    case Choice::accept:request(false,0);cue=MenuCue::accept;break;
    case Choice::back:request(true,0);backSound=false;cue=MenuCue::cancel;break;
    default:break;
    }
    if(!s.teams.finished()) return;
    if(s.teams.backward) enterDrivers(true,input);
    else enterVehicles(false);
}

void MenuFlow::enterSeriesCourse() {
    auto& s=*single;
    auto& flow=s.trial.emplace(top.retro,unsigned(s.cups.target.cup));
    flow.versus=true;
    flow.handoff=int(s.cups.intro);
    flow.fadeEnd=s.cups.intro;
    lookupVariants(flow);
    s.page=Screen::seriesCourse;
    frame={};
    leaveAt=-1;
}

void MenuFlow::enterBattleGroups(bool backwards) {
    auto& s=*single;
    auto& flow=s.groups;
    flow.groups=series::stageGroups(top.retro,battleStages);
    if(flow.group>=flow.groups) flow.group=0;
    flow.enter(backwards);
    s.page=Screen::battleGroup;
    frame={};
    leaveAt=-1;
    frame.enteringBackward=backwards;
}

void MenuFlow::updateBattleGroups(Input input) {
    auto& s=*single;
    auto& flow=s.groups;
    using Choice=port::battle::Action;
    switch(flow.step(input)) {
    case Choice::focus:cue=MenuCue::move;break;
    case Choice::accept:
        cue=MenuCue::trialAccept;
        enterBattleStage();
        return;
    case Choice::back:
        request(true,0);
        backSound=false;
        cue=MenuCue::cancel;
        // Back from a later round leaves the battle, fading out to the main menu.
        if(s.seriesNext) s.exitAge=0;
        break;
    default:break;
    }
    if(!flow.finished()) return;
    if(s.seriesNext) {
        s.page=Screen::background;
        s.loading=1;
    } else enterHandling(false,true);
}

void MenuFlow::enterBattleStage() {
    auto& s=*single;
    auto& flow=s.trial.emplace(top.retro,s.groups.group);
    flow.versus=true;
    flow.courses=series::groupStages(top.retro,battleStages,s.groups.group);
    flow.handoff=int(port::cup::introTime);
    flow.fadeEnd=port::cup::introTime;
    s.page=Screen::battleStage;
    frame={};
    leaveAt=-1;
}

void MenuFlow::continueSeries(const race::Selection& next) {
    auto& s=*single;
    s.seriesNext=next;
    s.exitAge=s.destination=-1;
    s.sectionAge=0;
    s.trial.reset();
    cue=MenuCue::none;
    // With Courses or Stages on Choose the next race opens the cups or stage groups again, on the
    // group last chosen.
    if(battle()) enterBattleGroups(false);
    else enterCups();
    delayed.fill(present());
}

std::optional<race::Selection> MenuFlow::seriesSelection() const {
    const auto& s=*single;
    if(s.destination!=port::cup::raceSection || !s.trial || s.drivers.driver<0 || s.vehicle<0) return std::nullopt;
    const grand_prix::Course course{s.trial->cup,s.trial->race,s.trial->variant};
    if(s.seriesNext) {
        auto next=*s.seriesNext;
        next.cup=course.cup;
        next.race=course.race;
        next.variant=course.variant;
        return next;
    }
    const auto& settings=preferences.at(slot);
    return series::firstRace(s.rules.rules,top.retro,
                             {unsigned(s.drivers.driver),s.drivers.costume(),unsigned(s.vehicle),settings.transmission,
                              settings.drift==2},
                             course);
}

std::optional<race::Selection> MenuFlow::battleSelection() const {
    const auto& s=*single;
    if(s.destination!=port::cup::raceSection || !s.trial || s.drivers.driver<0 || s.vehicle<0) return std::nullopt;
    const unsigned group=race::battleGroupSize(top.retro);
    if(s.seriesNext) {
        auto next=*s.seriesNext;
        next.cup=s.trial->cup;
        next.race=s.trial->race;
        return next;
    }
    const auto& settings=preferences.at(slot);
    return series::firstBattle(playedBattleRules(),s.game,top.retro,
                               {unsigned(s.drivers.driver),s.drivers.costume(),unsigned(s.vehicle),
                                settings.transmission,settings.drift==2},
                               s.trial->cup*group+s.trial->race);
}

grand_prix::Plan MenuFlow::racePlan() const {
    const auto choice=raceSelection();
    if(choice && battle())
        return series::battlePlan(playedBattleRules(),top.retro,battleArena(*choice,top.retro),battleStages);
    if(!choice || !versus()) return {};
    return series::plan(single->rules.rules,{choice->cup,choice->race,choice->variant},seriesCourses);
}
}  // namespace native::menu
