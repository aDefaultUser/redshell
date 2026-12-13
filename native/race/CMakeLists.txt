target_sources(startup PRIVATE
    race_scene.cpp race_grid.cpp route.cpp laps.cpp rkg.cpp trial_ghost.cpp
    course_assets.cpp course_model.cpp course_camera.cpp course_renderer.cpp
    course_physics.cpp water.cpp course_objects.cpp course_extensions.cpp course_platforms.cpp kinoko.cpp moving_objects.cpp timed_objects.cpp analytic_floors.cpp
    belts.cpp table_trig.cpp sea.cpp dynamics.cpp suspension.cpp half_pipe.cpp driver.cpp trick.cpp cpu_control.cpp cpu_items.cpp cpu_field.cpp rank_manager.cpp
    rider_model.cpp rider_motion.cpp racer_renderer.cpp racer_material.cpp racer_light.cpp)
target_include_directories(startup PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_sources(startup PRIVATE object_model.cpp object_renderer.cpp)
target_sources(startup PRIVATE hud.cpp hud_item.cpp hud_layout.cpp hud_map.cpp hud_renderer.cpp item_presentation.cpp)
target_sources(startup PRIVATE course_effects.cpp)
target_sources(startup PRIVATE starting_signal.cpp)
target_sources(startup PRIVATE cannon.cpp race_items.cpp item_effects.cpp item_boxes.cpp traffic.cpp)
target_sources(startup PRIVATE battle.cpp)
