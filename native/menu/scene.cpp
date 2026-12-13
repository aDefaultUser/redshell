#include "scene.hpp"
#include "single_scene.hpp"
#include "options_pages.hpp"

#include "license_cards.hpp"
#include "create_picker.hpp"
#include "menu_movie.hpp"
#include "menu_navigation.hpp"
#include "menu_new.hpp"
#include "menu_options.hpp"
#include "menu_panels.hpp"
#include "menu_renderer.hpp"
#include "mod_settings_view.hpp"
#include "portrait/menu_portrait.hpp"
#include "prompt/fonts/message.hpp"
#include "top_footer.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace native::menu {
struct MenuScene::Data {
    std::filesystem::path root,modDir;
    const Font& normal;
    const MenuResources& resources;
    bool retro;
    std::array<bool,4> saved{};
    Font extension;
    Navigation navigation;
    LicenseCards cards;
    OptionsButton options;
    NewLicense newLicense;
    TopFooter footer;
    TopPanels panels;
    std::unique_ptr<TopMovie> movie;
    MenuResources other,single;
    GuestPicker picker;
    CreateDialogs dialogs;
    Renderer render,otherRender;
    std::unique_ptr<SingleScene> raceMenus;
    std::unique_ptr<MenuResources> channel;
    std::unique_ptr<Renderer> channelRender;
    std::unique_ptr<OptionsPages> channelPage,settingsPage;
    std::unique_ptr<Renderer> singleRender;
    std::unique_ptr<ModSettings> channelSettings,singleSettings;
    std::array<std::optional<Texture>,6> portraits;
    int smallGuest{-1};
    std::u16string pickerCaption;
    DrawList layers;
    std::u16string selectCaption, newCaption, menuCaption;

    std::u16string text(unsigned id) const {
        return readMessage(resources.at("message/Menu.bmg"),id);
    }

    Data(const std::filesystem::path& files, const MenuResources& archive, const Font& font, const std::filesystem::path& mod, bool existing,TitleRenderer& background)
        : root(files),modDir(mod),normal(font),resources(archive),retro(!mod.empty()),saved{existing},
          extension(readFont(resources.at("tt_kart_extension_font.brfnt"))),
          navigation(retro,font,extension,text(0x7d1)),cards(retro,font),
          options(font,resources.at("message/Menu.bmg")),newLicense(retro,font,text(0x835),text(0x7d0)),
          footer(retro,font,resources),panels(retro,font,resources),
          other(files,mod,0x45),single(files,mod,0x48),
          picker(retro,font,other.message(0x89a),other.message(0x89b)),
          dialogs(retro,font,extension,other.at("message/Menu.bmg")),
          render(resources,font,extension),otherRender(other,font,extension),pickerCaption(other.message(0x899)),
          selectCaption(retro ? u"5211cdce" : text(0x838)),newCaption(text(0x836)),menuCaption(text(0x7e2)) {
        layers.reserve(700);
        background.loadSectionArt(other,single);
        if (existing) render.setImage("mii/0",portrait(0));
    }

    const Texture& portrait(unsigned guest) {
        auto& image = portraits.at(guest);
        if (!image) image = menuGuestPortrait(root,guest,96);
        return *image;
    }

    void chooseGuest(const PageFrame& frame) {
        if (!frame.tick && !frame.enteringBackward) {
            for (unsigned g=0;g<portraits.size();++g)
                otherRender.setImage("mii-guest/"+std::to_string(g),portrait(g));
        }
        constexpr int reverseDelay=5;
        header(frame,pickerCaption,reverseDelay);
        picker.draw(layers,frame,[&]{
            const auto first=layers.size();
            navigation.back(layers,frame);
            const int duration=11+(frame.enteringBackward ? reverseDelay : 0);
            int remaining=duration-int(std::min(frame.tick,unsigned(duration)));
            if(frame.sinceLeave>=0) remaining=frame.sinceLeave+1-(frame.backward ? reverseDelay : 0);
            const int opacity=255*(10-std::clamp(remaining,0,10))/10;
            for(auto i=first;i<layers.size();++i) {
                auto& q=layers[i];
                auto pane=i-first;
                q.layer=pane==0 ? 1.f : pane<3 ? 0.f : 1.5f;
                if(q.paint==Paint::texture) {
                    for(auto& v:q.vertices) v.tint[3]=v.tint[3]*opacity/255;
                } else q.multiply[3]=q.multiply[3]*opacity/255;
            }
        });
    }

    void created(const Display& display) {
        if(display.frame.tick==0) {
            const auto& image=portrait(display.guest);
            const auto key="mii/"+std::to_string(display.slot);
            saved.at(display.slot)=true;
            render.setImage(key,image);
            otherRender.setImage(key,image);
        }
        header(display.frame,newCaption);
        dialogs.saved(layers,display.frame);
        cards.drawCreated(layers,display.frame,display.slot);
    }

    void back(const PageFrame& frame,float level) {
        auto start=layers.size();
        navigation.back(layers,frame);
        for(auto i=start;i<layers.size();++i) layers[i].layer=level;
    }

    void select(const PageFrame& frame) {
        navigation.header(layers,frame,selectCaption);
        for (auto control:cards.advance(frame)) {
            if (control<4) cards.draw(layers,frame,control,saved[control]);
            else if (control==4) options.draw(layers,frame);
            else back(frame,retro ? 2.5f : 1.5f);
        }
    }

    void loadChannel() {
        if(channel) return;
        channel=std::make_unique<MenuResources>(root,modDir,0x8c);
        channelRender=std::make_unique<Renderer>(*channel,normal,extension);
        channelPage=std::make_unique<OptionsPages>(retro,normal,extension,*channel);
    }

    void drawOptions(const Display& display) {
        loadChannel();
        channelPage->drawOptions(layers,display.frame);
        applyModColors(layers,display.palette);
        channelRender->draw(layers);
    }

    // Each originating section draws the settings pages from its own archive.
    void drawModSettings(const Display& display) {
        const auto& flow=display.modSettings.value();
        if(flow.origin==port::mod_settings::Origin::options) {
            loadChannel();
            if(!channelSettings) channelSettings=std::make_unique<ModSettings>(normal,extension,*channel);
            channelSettings->draw(layers,display.frame,flow);
            return channelRender->draw(layers);
        }
        if(!singleSettings) {
            singleRender=std::make_unique<Renderer>(single,normal,extension);
            singleSettings=std::make_unique<ModSettings>(normal,extension,single);
        }
        singleSettings->draw(layers,display.frame,flow);
        singleRender->draw(layers);
    }

    void drawSettings(const Display& display) {
        if(!settingsPage) settingsPage=std::make_unique<OptionsPages>(retro,normal,extension,other);
        if(display.frame.tick==0) otherRender.setImage("mii/"+std::to_string(display.slot),portrait(display.guest));
        settingsPage->drawLicenseSettings(layers,display.frame,display.slot);
        applyModColors(layers,display.palette);
        otherRender.draw(layers);
    }

    void mainMenu(const PageFrame& frame,unsigned guest) {
        if (!movie) {
            movie=std::make_unique<TopMovie>(root/"thp/title/top_menu.thp");
        }
        if(smallGuest!=int(guest)) {
            render.setImage("mii-small/0",menuGuestPortrait(root,guest,48));
            smallGuest=int(guest);
        }
        if (frame.tick>=unsigned(frame.movieStart)) {
            const auto& planes=movie->at(frame.tick,frame.movieStart);
            render.setVideo(planes.y,planes.u,planes.v);
        }
        footer.draw(layers,frame);
        header(frame,menuCaption);
        panels.draw(layers,frame,1);
        panels.draw(layers,frame,2);
        if(!retro) panels.draw(layers,frame,3);
        back(frame,retro ? 2.5f : 1.5f);
        panels.draw(layers,frame,0);
        // The settings button is the first control to move on Back.
        auto settings=frame;
        if(settings.backward && settings.sinceLeave>=0) ++settings.sinceLeave;
        options.drawLicenseSettings(layers,settings);
    }

    void header(PageFrame frame,const std::u16string& caption,unsigned reverseDelay=3) {
        // Navigation already accounts for the two ticks on the license list.
        const unsigned extra=reverseDelay-std::min(reverseDelay,2u);
        if(frame.enteringBackward) frame.tick-=std::min(frame.tick,extra);
        if(frame.backward && frame.sinceLeave>=0) frame.sinceLeave=std::max(-1,frame.sinceLeave-int(extra));
        navigation.header(layers,frame,caption);
    }
};

MenuScene::MenuScene(const std::filesystem::path& files,const std::filesystem::path& mod,
                     const MenuResources& resources,const Font& normal,
                     bool existingPlayer,TitleRenderer& background)
    : data(std::make_unique<Data>(files,resources,normal,mod,existingPlayer,background)) {}
MenuScene::~MenuScene()=default;

void MenuScene::drawModel(const Display& display) {
    auto& scene=*data;
    if(display.backdrop!=Section::singlePlayer) return;
    if(!scene.raceMenus) scene.raceMenus=std::make_unique<SingleScene>(scene.root,scene.modDir,scene.single,
                                                                     scene.normal,scene.extension);
    scene.raceMenus->model(display);
}

void MenuScene::draw(const Display& display) {
    auto& scene=*data;
    auto& out=scene.layers;
    out.clear();
    switch(display.page) {
    case Screen::select: scene.select(display.frame);break;
    case Screen::confirm:
        scene.header(display.frame,scene.newCaption);
        scene.back(display.frame,11.5f);
        scene.newLicense.draw(out,display.frame);
        break;
    case Screen::menu: scene.mainMenu(display.frame,display.guest);break;
    case Screen::picker: scene.chooseGuest(display.frame);break;
    case Screen::confirmGuest:
        scene.header(display.frame,scene.newCaption);
        scene.back(display.frame,11.5f);
        scene.dialogs.confirm(out,display.frame);
        break;
    case Screen::saved: scene.created(display);break;
    case Screen::notice:
        scene.header(display.frame,scene.newCaption);
        scene.dialogs.notice(out,display.frame,display.creationAge,scene.retro);
        break;
    case Screen::options:return scene.drawOptions(display);
    case Screen::settings:return scene.drawSettings(display);
    case Screen::modSettings:return scene.drawModSettings(display);
    case Screen::vehicles:
    case Screen::transmission:
    case Screen::drift:
    case Screen::cups:
    case Screen::trial:
    case Screen::seriesRules:
    case Screen::seriesCourse:
    case Screen::battleGame:
    case Screen::battleRules:
    case Screen::battleStage:
    case Screen::versusSelect:
    case Screen::teams:
    case Screen::battleGroup:
    case Screen::drivers:
    case Screen::modes:
    case Screen::classes:return scene.raceMenus->draw(display,out);
    case Screen::background:return;
    default: throw std::logic_error("Unexpected title scene page");
    }
    applyModColors(out,display.palette);
    (display.backdrop==Section::creation ? scene.otherRender : scene.render).draw(out);
}
}  // namespace native::menu
