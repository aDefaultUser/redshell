find_package(OpenGL REQUIRED COMPONENTS OpenGL EGL)
find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
add_executable(intro intro.cpp strap.cpp archive.cpp textures.cpp)
target_compile_features(intro PRIVATE cxx_std_20)
target_compile_options(intro PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(intro PRIVATE OpenGL::OpenGL OpenGL::EGL OpenSSL::Crypto)

find_package(SDL3 REQUIRED CONFIG)
add_executable(startup startup.cpp strap.cpp archive.cpp textures.cpp art/title.cpp art/title_renderer.cpp
                       prompt/prompt.cpp prompt/fonts/font.cpp audio/startup_audio.cpp)
target_compile_features(startup PRIVATE cxx_std_20)
target_include_directories(startup PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(startup PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(startup PRIVATE OpenGL::OpenGL OpenGL::EGL OpenSSL::Crypto SDL3::SDL3)

add_executable(check_audio audio/test.cpp audio/startup_audio.cpp)
target_compile_features(check_audio PRIVATE cxx_std_20)
target_compile_options(check_audio PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_race_cues audio/race_cues_test.cpp audio/startup_audio.cpp)
target_compile_features(check_race_cues PRIVATE cxx_std_20)
target_compile_options(check_race_cues PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_trial menu/trial_test.cpp menu/grand_prix.cpp menu/trial_results.cpp)
target_compile_features(check_trial PRIVATE cxx_std_20)
target_include_directories(check_trial PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" logic race)
target_compile_options(check_trial PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

target_sources(startup PRIVATE
    menu/scene.cpp menu/menu_flow.cpp menu/create_picker.cpp menu/license_cards.cpp menu/menu_movie.cpp menu/menu_navigation.cpp
    menu/menu_new.cpp menu/menu_options.cpp menu/menu_panels.cpp menu/menu_renderer.cpp
    menu/menu_resources.cpp menu/menu_thumbs.cpp menu/top_footer.cpp
    portrait/menu_portrait.cpp portrait/portrait_body.cpp portrait/portrait_light.cpp portrait/portrait_mesh.cpp)
target_include_directories(startup PRIVATE logic menu portrait)
target_sources(startup PRIVATE
    live_input.cpp menu/single_scene.cpp menu/menu_single.cpp menu/menu_class.cpp menu/single_footer.cpp menu/options_pages.cpp
    back/back_renderer.cpp back/back_motion.cpp back/back_model.cpp)
target_include_directories(startup PRIVATE back)
target_sources(startup PRIVATE menu/menu_driver.cpp driver/driver_motion.cpp driver/driver_renderer.cpp driver/driver_model.cpp)
target_include_directories(startup PRIVATE driver)
target_sources(startup PRIVATE presentation.cpp subframes/subframes.cpp)
target_sources(startup PRIVATE menu/kart_info.cpp menu/kart_menu.cpp menu/cup_menu.cpp)
target_sources(startup PRIVATE logic/mod_settings.cpp menu/mod_settings_view.cpp)
target_sources(startup PRIVATE menu/grand_prix.cpp menu/race_pages.cpp menu/layout_control.cpp menu/trial_results.cpp menu/series.cpp menu/series_menu.cpp)
add_subdirectory(race)

add_executable(check_series menu/series_test.cpp menu/series.cpp menu/grand_prix.cpp menu/menu_flow.cpp
                            menu/menu_movie.cpp logic/mod_settings.cpp driver/driver_motion.cpp back/back_motion.cpp)
target_compile_features(check_series PRIVATE cxx_std_20)
target_include_directories(check_series PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" logic menu race driver back portrait)
target_compile_options(check_series PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_battle_flow menu/battle_test.cpp menu/series.cpp menu/grand_prix.cpp)
target_compile_features(check_battle_flow PRIVATE cxx_std_20)
target_include_directories(check_battle_flow PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" logic menu race)
target_compile_options(check_battle_flow PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_series_pages menu/series_menu_test.cpp menu/series_menu.cpp menu/layout_control.cpp
                                  menu/menu_resources.cpp menu/menu_movie.cpp menu/top_footer.cpp menu/series.cpp
                                  menu/grand_prix.cpp race/hud_layout.cpp prompt/fonts/font.cpp archive.cpp textures.cpp)
target_compile_features(check_series_pages PRIVATE cxx_std_20)
target_include_directories(check_series_pages PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" logic menu race)
target_compile_options(check_series_pages PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

# The item world collides objects with the course, so its checks link the course physics.
set(item_world_sources race/race_items.cpp race/item_effects.cpp race/item_boxes.cpp race/course_physics.cpp
    race/course_extensions.cpp race/course_objects.cpp race/course_platforms.cpp race/kinoko.cpp
    race/moving_objects.cpp race/timed_objects.cpp race/analytic_floors.cpp race/belts.cpp race/table_trig.cpp
    race/sea.cpp race/suspension.cpp race/rank_manager.cpp race/route.cpp archive.cpp)
add_executable(check_items race/race_items_test.cpp race/cpu_items.cpp ${item_world_sources})
target_compile_features(check_items PRIVATE cxx_std_20)
target_include_directories(check_items PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_items PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_items PRIVATE OpenSSL::Crypto)

add_executable(check_traffic race/traffic_test.cpp race/traffic.cpp ${item_world_sources})
target_compile_features(check_traffic PRIVATE cxx_std_20)
target_include_directories(check_traffic PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_traffic PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_traffic PRIVATE OpenSSL::Crypto)

add_executable(check_item_boxes race/item_boxes_test.cpp ${item_world_sources})
target_compile_features(check_item_boxes PRIVATE cxx_std_20)
target_include_directories(check_item_boxes PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_item_boxes PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_item_boxes PRIVATE OpenSSL::Crypto)

add_executable(check_route race/route_test.cpp race/route.cpp race/laps.cpp)
target_compile_features(check_route PRIVATE cxx_std_20)
target_include_directories(check_route PRIVATE race)
target_compile_options(check_route PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_ghost race/trial_ghost_test.cpp race/trial_ghost.cpp race/rkg.cpp race/course_assets.cpp archive.cpp
                           textures.cpp driver/driver_model.cpp back/back_model.cpp menu/menu_resources.cpp)
target_compile_features(check_ghost PRIVATE cxx_std_20)
target_include_directories(check_ghost PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race driver back menu)
target_compile_options(check_ghost PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_ghost PRIVATE OpenSSL::Crypto)

add_executable(check_extensions race/course_extensions_test.cpp race/course_extensions.cpp race/course_objects.cpp
               race/course_physics.cpp race/course_platforms.cpp race/kinoko.cpp race/analytic_floors.cpp race/belts.cpp
               race/moving_objects.cpp race/timed_objects.cpp race/table_trig.cpp race/sea.cpp race/suspension.cpp)
target_compile_features(check_extensions PRIVATE cxx_std_20)
target_include_directories(check_extensions PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_extensions PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_timed race/timed_objects_test.cpp race/timed_objects.cpp race/moving_objects.cpp race/course_platforms.cpp
               race/analytic_floors.cpp race/kinoko.cpp race/table_trig.cpp)
target_compile_features(check_timed PRIVATE cxx_std_20)
target_include_directories(check_timed PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_timed PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_hud_item race/hud_item_test.cpp race/hud_item.cpp)
target_compile_features(check_hud_item PRIVATE cxx_std_20)
target_include_directories(check_hud_item PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_hud_item PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_course_model race/course_model_test.cpp race/course_model.cpp textures.cpp
               menu/menu_resources.cpp archive.cpp)
target_compile_features(check_course_model PRIVATE cxx_std_20)
target_include_directories(check_course_model PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race menu)
target_compile_options(check_course_model PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_course_model PRIVATE OpenSSL::Crypto)

add_executable(check_landing race/landing_turn_test.cpp)
target_compile_features(check_landing PRIVATE cxx_std_20)
target_include_directories(check_landing PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_landing PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_driving race/driving_test.cpp race/course_camera.cpp race/dynamics.cpp race/suspension.cpp
                             race/water.cpp race/course_physics.cpp race/course_platforms.cpp race/kinoko.cpp
                             race/analytic_floors.cpp race/belts.cpp race/moving_objects.cpp race/timed_objects.cpp
                             race/table_trig.cpp race/sea.cpp race/route.cpp archive.cpp)
target_compile_features(check_driving PRIVATE cxx_std_20)
target_include_directories(check_driving PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_driving PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_handling race/retro_handling_test.cpp)
target_compile_features(check_handling PRIVATE cxx_std_20)
target_include_directories(check_handling PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_handling PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_rescue race/rescue_test.cpp race/driver.cpp race/dynamics.cpp race/suspension.cpp race/half_pipe.cpp
                            race/trick.cpp race/water.cpp race/cannon.cpp race/course_physics.cpp race/course_platforms.cpp
                            race/kinoko.cpp race/analytic_floors.cpp race/belts.cpp race/moving_objects.cpp
                            race/timed_objects.cpp race/table_trig.cpp race/sea.cpp race/route.cpp archive.cpp)
target_compile_features(check_rescue PRIVATE cxx_std_20)
target_include_directories(check_rescue PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_rescue PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_press race/press_test.cpp race/driver.cpp race/dynamics.cpp race/suspension.cpp race/half_pipe.cpp
                           race/trick.cpp race/water.cpp race/cannon.cpp race/course_physics.cpp race/course_platforms.cpp
                           race/kinoko.cpp race/analytic_floors.cpp race/belts.cpp race/moving_objects.cpp
                           race/timed_objects.cpp race/table_trig.cpp race/sea.cpp race/route.cpp archive.cpp)
target_compile_features(check_press PRIVATE cxx_std_20)
target_include_directories(check_press PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_press PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_damage race/damage_test.cpp race/driver.cpp race/dynamics.cpp race/half_pipe.cpp race/trick.cpp
                            race/water.cpp race/cannon.cpp ${item_world_sources})
target_compile_features(check_damage PRIVATE cxx_std_20)
target_include_directories(check_damage PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_damage PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_damage PRIVATE OpenSSL::Crypto)

add_executable(check_cpu_route race/cpu_route_test.cpp race/cpu_field.cpp race/cpu_control.cpp race/cpu_items.cpp
                               race/driver.cpp race/dynamics.cpp race/half_pipe.cpp race/trick.cpp race/water.cpp
                               race/cannon.cpp race/course_assets.cpp ${item_world_sources})
target_compile_features(check_cpu_route PRIVATE cxx_std_20)
target_include_directories(check_cpu_route PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_cpu_route PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_cpu_route PRIVATE OpenSSL::Crypto)

add_executable(check_battle race/battle_test.cpp race/battle.cpp race/driver.cpp race/dynamics.cpp race/half_pipe.cpp
                            race/trick.cpp race/water.cpp race/cannon.cpp race/course_assets.cpp ${item_world_sources})
target_compile_features(check_battle PRIVATE cxx_std_20)
target_include_directories(check_battle PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_battle PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_battle PRIVATE OpenSSL::Crypto)

add_executable(check_lighting race/racer_light_test.cpp race/racer_light.cpp)
target_compile_features(check_lighting PRIVATE cxx_std_20)
target_include_directories(check_lighting PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_lighting PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

add_executable(check_item_effects race/item_effects_test.cpp ${item_world_sources})
target_compile_features(check_item_effects PRIVATE cxx_std_20)
target_include_directories(check_item_effects PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_item_effects PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_item_effects PRIVATE OpenSSL::Crypto)

add_executable(check_racer_look race/racer_look_test.cpp race/rider_model.cpp race/rider_motion.cpp textures.cpp
                                menu/menu_resources.cpp driver/driver_model.cpp back/back_model.cpp back/back_motion.cpp
                                ${item_world_sources})
target_compile_features(check_racer_look PRIVATE cxx_std_20)
target_include_directories(check_racer_look PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race driver back menu)
target_compile_options(check_racer_look PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_racer_look PRIVATE OpenSSL::Crypto)

add_executable(check_item_presentation race/item_presentation_test.cpp race/item_presentation.cpp race/hud_layout.cpp
                                       race/object_model.cpp textures.cpp menu/menu_resources.cpp archive.cpp)
target_compile_features(check_item_presentation PRIVATE cxx_std_20)
target_include_directories(check_item_presentation PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race menu)
target_compile_options(check_item_presentation PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_item_presentation PRIVATE OpenSSL::Crypto)

# check_audio compares the startup mix with reference WAVs, so it only runs by hand.
# check_item_effects and check_battle also run their course cases, check_rescue its real kart case,
# check_damage its real kart and bike cases, check_racer_look and check_item_presentation their data
# cases, check_race_cues its mixer cases and check_items its item tables, when REDSHELL_FILES names the
# extracted disc's files directory; check_battle adds Retro Rewind's arenas, check_items its item tables
# and check_item_presentation the Mega cloud's assets when REDSHELL_MOD names the RetroRewind6 folder.
# check_series_pages draws the VS and Battle select and rules pages from the same folders.
add_test(NAME check_trial COMMAND check_trial)
add_test(NAME check_series COMMAND check_series)
add_test(NAME check_items COMMAND check_items)
add_test(NAME check_route COMMAND check_route)
add_test(NAME check_hud_item COMMAND check_hud_item)
add_test(NAME check_course_model COMMAND check_course_model)
add_test(NAME check_ghost COMMAND check_ghost)
add_test(NAME check_extensions COMMAND check_extensions)
add_test(NAME check_timed COMMAND check_timed)
add_test(NAME check_item_boxes COMMAND check_item_boxes)
add_test(NAME check_traffic COMMAND check_traffic)
add_test(NAME check_item_effects COMMAND check_item_effects)
add_test(NAME check_rescue COMMAND check_rescue)
add_test(NAME check_press COMMAND check_press)
add_test(NAME check_damage COMMAND check_damage)
add_test(NAME check_landing COMMAND check_landing)
add_test(NAME check_driving COMMAND check_driving)
add_test(NAME check_handling COMMAND check_handling)
add_test(NAME check_cpu_route COMMAND check_cpu_route)
add_test(NAME check_lighting COMMAND check_lighting)
add_test(NAME check_battle_flow COMMAND check_battle_flow)
add_test(NAME check_series_pages COMMAND check_series_pages)
add_test(NAME check_battle COMMAND check_battle)
add_test(NAME check_racer_look COMMAND check_racer_look)
add_test(NAME check_race_cues COMMAND check_race_cues)
add_test(NAME check_item_presentation COMMAND check_item_presentation)
set(REDSHELL_FILES "" CACHE PATH "Extracted disc files directory for the optional data checks")
set(REDSHELL_MOD "" CACHE PATH "Retro Rewind folder for the optional data checks")
if(REDSHELL_FILES)
    add_test(NAME check_item_effects_data COMMAND check_item_effects "${REDSHELL_FILES}")
    add_test(NAME check_rescue_data COMMAND check_rescue "${REDSHELL_FILES}")
    add_test(NAME check_damage_data COMMAND check_damage "${REDSHELL_FILES}")
    add_test(NAME check_cpu_route_data COMMAND check_cpu_route "${REDSHELL_FILES}")
    add_test(NAME check_battle_data COMMAND check_battle "${REDSHELL_FILES}")
    add_test(NAME check_items_data COMMAND check_items --tables "${REDSHELL_FILES}/Race/Common.szs" -)
    add_test(NAME check_series_pages_data COMMAND check_series_pages "${REDSHELL_FILES}")
    if(REDSHELL_MOD)
        add_test(NAME check_battle_mod_data COMMAND check_battle "${REDSHELL_FILES}" "${REDSHELL_MOD}")
        add_test(NAME check_items_mod_data COMMAND check_items --tables "${REDSHELL_FILES}/Race/Common.szs"
                 "${REDSHELL_MOD}/Assets/CommonAssets.szs")
        add_test(NAME check_item_presentation_mod_data COMMAND check_item_presentation "${REDSHELL_FILES}" "${REDSHELL_MOD}")
        add_test(NAME check_series_pages_mod_data COMMAND check_series_pages "${REDSHELL_FILES}" "${REDSHELL_MOD}")
    endif()
    add_test(NAME check_racer_look_data COMMAND check_racer_look "${REDSHELL_FILES}")
    add_test(NAME check_race_cues_data COMMAND check_race_cues "${REDSHELL_FILES}/sound/revo_kart.brsar")
    add_test(NAME check_item_presentation_data COMMAND check_item_presentation "${REDSHELL_FILES}")
endif()
