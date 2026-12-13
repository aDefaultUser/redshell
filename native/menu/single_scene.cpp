#include "single_scene.hpp"
#include "mod_settings_view.hpp"
#include "subframes/subframes.hpp"

namespace native::menu {

SingleScene::SingleScene(const std::filesystem::path& files, const std::filesystem::path& mod,
                         const MenuResources& archive,const Font& normal,const Font& extension)
    : retro(!mod.empty()),backdrop(files,mod), renderer(archive,normal,extension),modes(retro,normal,archive),
      modeFooter(retro,normal,extension,archive),
      classFooter(retro,normal,extension,archive,SingleFooter::Page::classes),
      driverFooter(retro,normal,extension,archive,SingleFooter::Page::characters),
      classes(retro,normal,archive),drivers(retro,normal,archive,u"Player",mod),preview(files,mod),
      karts(retro,normal,archive),info(retro,normal,extension,archive),cups(retro,normal,extension,archive),
      modeVideo(MoviePage::single,files,mod),classVideo(MoviePage::engineClass,files,mod),
      transmissionVideo(MoviePage::transmission,files,mod),driftVideo(MoviePage::drift,files,mod),
      cupVideo(MoviePage::cup,files,mod) {
    if(retro) settings.emplace(normal,archive.at("message/Menu.bmg"));
    for(const auto& [name,texture]:drivers.portraits()) renderer.setImage(name,texture);
}

void SingleScene::model(const Display& display) {
    if(display.sectionAge==0) {selection={};drivers.reset();}
    else selection.advance(display.model);
    // Two confirmation frames share the driver's last reflection row with the trophy.
    selection.reflection = display.pose.phase == driver::Phase::confirm && display.pose.tick < 2
        ? preview.reflectionRow(display.pose) : back::Vector{0,0,1};
    backdrop.draw(selection);
}

void SingleScene::playMovie(ButtonMovie& video, const PageFrame& frame, bool fromSettings) {
    if(const auto* image=video.at(frame.tick,frame.enteringBackward,fromSettings)) {
        renderer.setVideo(image->y,image->u,image->v,image->width,image->height);
    }
}

void SingleScene::drawPreview(const Display& display) {
    if(display.driver!=selectedDriver || display.vehicle!=selectedVehicle || display.costume!=selectedCostume) {
        preview.select(display.driver,display.vehicle,display.costume);
        selectedDriver=display.driver;
        selectedVehicle=display.vehicle;
        selectedCostume=display.costume;
    }
    subframes::drawPreview(renderer,preview,display.pose);
}

void SingleScene::draw(const Display& display, DrawList& layers) {
    const auto& frame=display.frame;
    // Every page takes the Retro Rewind menu color before submission.
    const auto submit=[&] {
        applyModColors(layers,display.palette);
        renderer.draw(layers);
    };
    if(display.page==Screen::drivers) {
        drawPreview(display);
        drivers.draw(layers,frame,[&] {
            driverFooter.header(layers,frame);
            driverFooter.back(layers,frame);
        },display.costumes);
        return submit();
    }
    if(display.page==Screen::vehicles) {
        drawPreview(display);
        const auto count=display.vehicleRows*display.vehicleColumns;
        const auto ids=std::span(display.vehicleIds).first(count);
        if(!frame.tick) {
            const auto height=KartMenu::badgeHeight(count,display.vehicleColumns);
            for(auto id:ids) {
                if(id<0) continue;
                auto image=preview.badge(id,192,height);
                renderer.setImage("vehicle/"+std::to_string(id),image);
            }
        }
        karts.preview(layers,frame,false,display.vehicleRows);
        info.vehicle(layers,frame,display.driver,display.vehicle,display.vehicleRows);
        karts.vehicle(layers,frame,ids,display.vehicleColumns);
        return submit();
    }
    if(display.page==Screen::transmission || display.page==Screen::drift) {
        const bool transmission=display.page==Screen::transmission;
        drawPreview(display);
        playMovie(transmission ? transmissionVideo : driftVideo,frame);
        karts.preview(layers,frame,true);
        info.handling(layers,frame,transmission);
        karts.drift(layers,frame,transmission,display.mirror);
        if(display.help) info.help(layers,*display.help,display.sectionAge,retro);
        return submit();
    }
    if(display.page==Screen::trial) {
        const auto& flow=display.trial.value();
        if(flow.page!=port::trial::Page::ghosts) drawPreview(display);
        cups.drawTrial(layers,flow,display.ghostMs);
        return submit();
    }
    if(display.page==Screen::cups) {
        drawPreview(display);
        playMovie(cupVideo,frame);
        cups.draw(layers,display.cup.value());
        return submit();
    }
    const bool isClass=display.page==Screen::classes;
    // The modes page records its movie start, which differs on a return from the Retro Rewind settings.
    playMovie(isClass ? classVideo : modeVideo,frame,
              !isClass && frame.movieStart==int(ButtonMovie::firstTick(MoviePage::single,true,true)));
    if(isClass) {
        classFooter.help(layers,frame,display.helpId);
        classFooter.header(layers,frame);
        classes.draw(layers,frame,[&]{classFooter.back(layers,frame);},
                     std::span(display.choices).first(display.choiceCount),display.showSwitch,display.sectionAge);
    } else {
        modeFooter.help(layers,frame);
        modeFooter.header(layers,frame);
        modes.draw(layers,frame,[&](int control) {
            if(control==5 && settings) settings->draw(layers,frame);
            if(control==6) modeFooter.back(layers,frame);
        });
    }
    submit();
}
}
