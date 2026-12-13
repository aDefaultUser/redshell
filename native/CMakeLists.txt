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
target_sources(startup PRIVATE menu/grand_prix.cpp menu/race_pages.cpp menu/trial_results.cpp)
add_subdirectory(race)

add_executable(check_items race/race_items_test.cpp race/race_items.cpp race/rank_manager.cpp race/route.cpp archive.cpp)
target_compile_features(check_items PRIVATE cxx_std_20)
target_include_directories(check_items PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_items PRIVATE -ffp-contract=off -Wall -Wextra -Werror)
target_link_libraries(check_items PRIVATE OpenSSL::Crypto)

add_executable(check_hud_item race/hud_item_test.cpp race/hud_item.cpp)
target_compile_features(check_hud_item PRIVATE cxx_std_20)
target_include_directories(check_hud_item PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" race)
target_compile_options(check_hud_item PRIVATE -ffp-contract=off -Wall -Wextra -Werror)

# check_audio compares the startup mix with reference WAVs, so it only runs by hand.
add_test(NAME check_trial COMMAND check_trial)
add_test(NAME check_items COMMAND check_items)
add_test(NAME check_hud_item COMMAND check_hud_item)
