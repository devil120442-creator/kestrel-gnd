# The UI's model: the menu's rows, what a key does, the settings the UI keeps,
# the receiver's controls as the menu shows them, and the HUD's look as
# numbers (canopy.hpp, projective.hpp). No graphics: two engines draw it -
# the VRX Pro's on GLES (hud/, render/), the AR9311s' on LVGL (ui_lvgl/) -
# and every build compiles it and runs its tests.
set(KESTREL_UI_SRC
    ui/model.cpp ui/controller.cpp ui/hud_data.cpp ui/preferences.cpp
    ui/receiver_controls.cpp ui/receiver_rows.cpp ui/hud_theme.cpp ui/menu_rows.cpp ui/hud_battery.cpp ui/keys.cpp ui/arena.cpp
    ui/gallery_stats.cpp ui/gallery_strip.cpp ui/sim_scenes.cpp
    ui/canopy_slots.cpp ui/remote_config.cpp ui/overlay_track.cpp ui/overlay_player.cpp ui/resources.cpp
    ui/flight_script.cpp ui/stick_keys.cpp)
list(TRANSFORM KESTREL_UI_SRC PREPEND "${PROJECT_SOURCE_DIR}/")
# What the model links beyond the base: zlib, for the recording's HUD overlay
# track (ui/overlay_track.hpp), which both engines fill. Static where the
# executables are (the AR9311 runtime). The builds with kestrel_module link
# these to their kg_ui (CMakeLists.txt).
if(CMAKE_EXE_LINKER_FLAGS MATCHES "-static")
    set(ZLIB_USE_STATIC_LIBS ON)
endif()
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
set(KESTREL_UI_LIBS ZLIB::ZLIB Threads::Threads)

# The builds without kestrel_module (the AR9311s', the LVGL tools alone) make
# kg_ui here; the others make it as a part (CMakeLists.txt).
macro(kestrel_ui_library)
    add_library(kg_ui STATIC ${KESTREL_UI_SRC})
    target_include_directories(kg_ui PUBLIC "${PROJECT_SOURCE_DIR}")
    # The settings file (base/): the base library where the build has one.
    if(TARGET kg_base)
        target_link_libraries(kg_ui PUBLIC kg_base)
    else()
        target_sources(kg_ui PRIVATE "${PROJECT_SOURCE_DIR}/base/settings.cpp")
        target_link_libraries(kg_ui PUBLIC pthread)
    endif()
    # The region's rules (region/), for SYSTEM > Where You Fly, likewise.
    if(TARGET kg_region)
        target_link_libraries(kg_ui PUBLIC kg_region)
    else()
        target_sources(kg_ui PRIVATE "${PROJECT_SOURCE_DIR}/region/zones.cpp"
            "${PROJECT_SOURCE_DIR}/region/zones_data.cpp" "${PROJECT_SOURCE_DIR}/region/fpv_rules.cpp")
    endif()
    target_link_libraries(kg_ui PUBLIC ${KESTREL_UI_LIBS})
    target_compile_options(kg_ui PRIVATE -Wall -Wextra -Wpedantic)
endmacro()

# Its tests, in every build.
macro(kestrel_ui_tests)
    if(KESTREL_TESTS)
        add_executable(ui_receiver_controls_test "${PROJECT_SOURCE_DIR}/ui/receiver_controls_tests.cpp")
        target_link_libraries(ui_receiver_controls_test PRIVATE kg_ui)
        add_test(NAME ui_receiver_controls COMMAND ui_receiver_controls_test)
        add_executable(ui_preferences_test "${PROJECT_SOURCE_DIR}/ui/preferences_tests.cpp")
        target_link_libraries(ui_preferences_test PRIVATE kg_ui)
        add_test(NAME ui_preferences COMMAND ui_preferences_test)
        add_executable(ui_controller_test "${PROJECT_SOURCE_DIR}/ui/controller_tests.cpp")
        target_link_libraries(ui_controller_test PRIVATE kg_ui)
        add_test(NAME ui_controller COMMAND ui_controller_test)
        add_executable(ui_menu_rows_test "${PROJECT_SOURCE_DIR}/ui/menu_rows_tests.cpp")
        target_link_libraries(ui_menu_rows_test PRIVATE kg_ui)
        add_test(NAME ui_menu_rows COMMAND ui_menu_rows_test)
        add_executable(ui_stick_keys_test "${PROJECT_SOURCE_DIR}/ui/stick_keys_tests.cpp")
        target_link_libraries(ui_stick_keys_test PRIVATE kg_ui)
        add_test(NAME ui_stick_keys COMMAND ui_stick_keys_test)
        add_executable(ui_hud_place_test "${PROJECT_SOURCE_DIR}/ui/hud_place_tests.cpp")
        target_link_libraries(ui_hud_place_test PRIVATE kg_ui)
        add_test(NAME ui_hud_place COMMAND ui_hud_place_test)
        add_executable(ui_arena_test "${PROJECT_SOURCE_DIR}/ui/arena_tests.cpp")
        target_link_libraries(ui_arena_test PRIVATE kg_ui)
        add_test(NAME ui_arena COMMAND ui_arena_test)
        add_executable(ui_resources_test "${PROJECT_SOURCE_DIR}/ui/resources_tests.cpp")
        target_link_libraries(ui_resources_test PRIVATE kg_ui)
        add_test(NAME ui_resources COMMAND ui_resources_test)
        # The region's and the channel page's controls, on the region's rules
        # (not in the LVGL tools' build, which has no region).
        if(TARGET kg_region)
            add_executable(ui_controls_test "${PROJECT_SOURCE_DIR}/ui/controls_tests.cpp")
            target_link_libraries(ui_controls_test PRIVATE kg_ui kg_region)
            add_test(NAME ui_controls COMMAND ui_controls_test)
        endif()
    endif()
endmacro()
