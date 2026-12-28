cmake_minimum_required(VERSION 3.13.0)

project(kestrel-gnd VERSION 1.0)
# The version as people read it, pre-release suffix included. project() only
# takes numbers, so the label is kept beside it and is what the binary reports.
# A release build (fpvOS's release.sh) passes its own, so the menu always
# shows the release it came from.
set(KESTREL_GND_VERSION_LABEL "2026.10.beta2" CACHE STRING "Version shown in the menu and logs")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Software HUD tools can be tested without the receiver's graphics/media SDKs.
option(KESTREL_LVGL_TOOLS_ONLY "Build only the LVGL frontend tools and tests" OFF)
if(KESTREL_LVGL_TOOLS_ONLY)
    option(KESTREL_TESTS "Build unit tests" OFF)
    if(KESTREL_TESTS)
        enable_testing()
    endif()
    include(ui/sources.cmake)
    kestrel_ui_library()
    kestrel_ui_tests()
    add_subdirectory(ui_lvgl)
    return()
endif()

add_compile_options("-Wno-address-of-packed-member")
include(cmake/features.cmake)
set(TARGET kestrel-gnd)

configure_file(kestrel_gnd_config.h.in kestrel_gnd_config.h)
configure_file(kestrel_gnd_features.h.in kestrel_gnd_features.h)

if(USE_RKMPP)
    message(STATUS "Building with rkmpp")
    add_definitions(-DUSE_RKMPP)
endif()

include(cmake/version.cmake)

# The AR9311 has a native V4L2/DRM pipeline and the software LVGL frontend.
# Select its sources before discovering GLES/FFmpeg/Rockchip dependencies.
if(KESTREL_HAL STREQUAL "ar9311")
    include(cmake/ascent.cmake)
    return()
endif()

# The system libraries, each linked by the parts that call it.
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED libavcodec libavformat libavutil libswscale)
pkg_check_modules(GFX REQUIRED gbm egl glesv2)
pkg_check_modules(DRM REQUIRED libdrm)
pkg_check_modules(CAIRO REQUIRED cairo)
set(_pkgs FFMPEG GFX DRM CAIRO)
set(_va_libs "")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "i.86|x86_64|amd64")
    pkg_check_modules(VAAPI REQUIRED libva libva-drm)
    add_definitions(-DUSE_VAAPI)
    list(APPEND _pkgs VAAPI)
    set(_va_libs ${VAAPI_LIBRARIES})
endif()
foreach(_pkg IN LISTS _pkgs)
    include_directories(${${_pkg}_INCLUDE_DIRS})
    link_directories(${${_pkg}_LIBRARY_DIRS})
    add_compile_options(${${_pkg}_CFLAGS_OTHER})
endforeach()

# Includes are from the source root ("radio/model.hpp"), and the generated
# headers (kestrel_gnd_features.h, kestrel_gnd_config.h) from the build's.
include_directories(. ${PROJECT_BINARY_DIR})

if(USE_RKMPP)
    # ${CMAKE_SYSROOT}/usr/include holds rockchip/ subdir with rk_mpi.h etc.
    include_directories(${CMAKE_SYSROOT}/usr/include)
endif()

# AR8030 baseband client (libar8030_client.so from the VRX firmware).
# Not shipped by any SDK package - it is imported from the device, so look for
# it in the sysroot and let -DAR8030_LIB=... override.
if(NOT AR8030_LIB)
    find_library(AR8030_LIB NAMES ar8030_client
                 PATHS ${CMAKE_SYSROOT}/usr/lib ${CMAKE_SYSROOT}/lib)
endif()
if(AR8030_LIB)
    message(STATUS "AR8030 client library: ${AR8030_LIB}")
    set(_ar8030_libs ${AR8030_LIB} dl)
else()
    message(WARNING "libar8030_client.so not found - --link=ar8030 will not work")
    set(_ar8030_libs "")
endif()

# Rockchip RGA (librga.so.2 from the goggle's stock firmware, installed by
# fpvOS's fpvos-vendor-libs; its headers are in include/rga). The screen
# recorder composites with it; without it, screen recording uses writeback.
set(_rk_libs "")
if(USE_RKMPP)
    set(_rk_libs rockchip_mpp)
    if(NOT RGA_LIB)
        find_library(RGA_LIB NAMES rga librga.so.2
                     PATHS ${CMAKE_SYSROOT}/usr/lib ${CMAKE_SYSROOT}/lib)
    endif()
endif()
if(USE_RKMPP AND RGA_LIB)
    message(STATUS "RGA library: ${RGA_LIB}")
    list(APPEND _rk_libs ${RGA_LIB})
else()
    message(STATUS "librga not found - screen recording falls back to writeback")
endif()

# kestrel_module(<part> FOLDERS <folder>... [DEPS <part>...] [SOURCES <file>...]
#                [LIBS <system library>...])
#
# One part of kestrel-gnd: the library kg_<part> of its SOURCES (an interface
# library when it has none), linked to the parts it is built on and to the
# system libraries it calls. Its line goes into KESTREL_LAYERS: the `layers`
# test fails on an include from a part that is not below it, and on parts
# built on each other in a circle (tools/check_layers.cmake).
set(KESTREL_LAYERS "")
function(kestrel_module name)
    cmake_parse_arguments(M "" "" "FOLDERS;DEPS;SOURCES;LIBS" ${ARGN})
    string(REPLACE ";" " " _folders "${M_FOLDERS}")
    string(REPLACE ";" " " _deps "${M_DEPS}")
    set(KESTREL_LAYERS ${KESTREL_LAYERS} "${name}: ${_folders} | ${_deps}" PARENT_SCOPE)
    set(_libs "")
    foreach(_d IN LISTS M_DEPS)
        list(APPEND _libs kg_${_d})
    endforeach()
    if(M_SOURCES)
        add_library(kg_${name} STATIC ${M_SOURCES})
        target_link_libraries(kg_${name} PUBLIC ${_libs} ${M_LIBS})
    else()
        add_library(kg_${name} INTERFACE)
        target_link_libraries(kg_${name} INTERFACE ${_libs} ${M_LIBS})
    endif()
endfunction()

# The parts, from the bottom up.
kestrel_module(third_party FOLDERS third_party include
    SOURCES third_party/qrcodegen.c)
kestrel_module(utils FOLDERS utils DEPS third_party
    SOURCES utils/Queue.cpp utils/Msg.cpp)
kestrel_module(base FOLDERS base DEPS utils
    SOURCES base/scheduling_helper.cpp base/prof.cpp base/sd_log.cpp base/frame_log.cpp
            base/ltrace.cpp base/video_pool.cpp base/restart.cpp base/settings.cpp base/shell.cpp
            base/frame_mode.cpp
    LIBS pthread m)
set(_hal_srcs hal/ffmpeg/vdec_ffmpeg.cpp hal/frame_length.cpp hal/plane_rules.cpp hal/wifi_ap.cpp
              hal/rockchip/vop2_frame_length.cpp)
if(USE_RKMPP)
    list(APPEND _hal_srcs hal/rockchip/vdec_rk.cpp hal/rockchip/mpp_encoder.cpp
                          hal/rockchip/rga_compositor.cpp hal/rockchip/rga_strips.cpp)
endif()
kestrel_module(hal FOLDERS hal DEPS base
    SOURCES ${_hal_srcs}
    LIBS ${FFMPEG_LIBRARIES} ${DRM_LIBRARIES} ${_va_libs} ${_rk_libs})
if(USE_RKMPP AND RGA_LIB)
    target_compile_definitions(kg_hal PRIVATE USE_RGA)
endif()
kestrel_module(bsp FOLDERS bsp DEPS base
    SOURCES bsp/board.cpp ${KESTREL_BOARD_SRC})
# The parts of the system as the rest sees them (interfaces, no code).
kestrel_module(system FOLDERS system DEPS base)
kestrel_module(region FOLDERS region DEPS base
    SOURCES region/zones.cpp region/zones_data.cpp region/fpv_rules.cpp)
kestrel_module(render FOLDERS render DEPS base
    SOURCES render/gl_context.cpp render/canvas_gles.cpp render/gles_2d.cpp render/text_cache.cpp
    LIBS ${GFX_LIBRARIES} ${CAIRO_LIBRARIES})
# radio/bb_sdk_shim.cpp is not here: it overrides a function inside
# libar8030_client.so, nothing of ours calls it, and a library would leave it
# out - it is built into each program that runs the radio (below).
kestrel_module(radio FOLDERS radio DEPS hal region system
    SOURCES radio/ar8030_link.cpp radio/ar8030_link_bb.cpp radio/ar8030_link_bind.cpp radio/ar8030_link_air.cpp
            radio/ar8030_link_rf.cpp radio/ar8030_link_stats.cpp radio/ar8030_link_video.cpp radio/bb_watchdog.cpp radio/ar8030_sky.cpp radio/model.cpp
            radio/air_imu.cpp radio/streams.cpp radio/video_out.cpp radio/strip_video.cpp
    LIBS ${_ar8030_libs})
kestrel_module(motion FOLDERS motion DEPS system
    SOURCES motion/imu_stream.cpp motion/imu_reader.cpp motion/tricks.cpp motion/trick_moves.cpp)
kestrel_module(msp FOLDERS msp DEPS motion
    SOURCES msp/betaflight_glyphs.cpp msp/msp_osd.cpp msp/msp_telem.cpp
    LIBS ${CAIRO_LIBRARIES})
kestrel_module(display FOLDERS display DEPS hal
    SOURCES display/kms/drm.c display/screen_id.c display/screen_tap.cpp display/renderer.cpp
            display/display_lock.cpp display/drm.cpp
    LIBS ${DRM_LIBRARIES} ${FFMPEG_LIBRARIES})
# The analog receiver: AnalogAscention's engine (third_party/analogascention,
# its demodulator built as its own Makefile builds it) on the radio's client.
set(_aa_srcs third_party/analogascention/aa_engine.c third_party/analogascention/ardsp.c
             third_party/analogascention/dma_tl.c third_party/analogascention/dma_tl4.c
             third_party/analogascention/aa_latdbg.c third_party/analogascention/aa_rxlog.c
             third_party/analogascention/aa_fast.c third_party/analogascention/aa_fusion.c)
# (AA_FAST: the fast decoder in, and AA_FUSION: the two-antenna pair stream's
# radio side (RADIO > Antennas FUSION), as AnalogAscention builds them. The
# pair stream runs only when the receiver asks for it, AA_FUSION_LOADED=1.)
set(_aa_flags "-O3 -ffast-math -w -DAA_FAST -DAA_FUSION")
# The lean decoder (aaf.c) as AnalogAscention builds it: its reference
# arithmetic models the CPU's half-precision floats exactly, so no -ffast-math.
set(_aaf_flags "-O3 -w")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    string(APPEND _aa_flags " -mcpu=cortex-a55")
    string(APPEND _aaf_flags " -mcpu=cortex-a55")
endif()
set_source_files_properties(${_aa_srcs} PROPERTIES COMPILE_FLAGS "${_aa_flags}")
set_source_files_properties(third_party/analogascention/aaf.c PROPERTIES COMPILE_FLAGS "${_aaf_flags}")
list(APPEND _aa_srcs third_party/analogascention/aaf.c)
kestrel_module(analog FOLDERS analog DEPS hal system
    SOURCES analog/analog_system.cpp analog/receiver.cpp ${_aa_srcs}
    LIBS ${_ar8030_libs} pthread m)
# The box's backends, each picked here: a file per box (KESTREL_BOARD), and
# what the boxes with KMS and GLES share.
kestrel_module(platform FOLDERS platform DEPS hal bsp render display system
    SOURCES platform/caps.cpp platform/kms_gles.cpp platform/gles_hud_layer.cpp platform/supply.cpp platform/temperature.cpp platform/pwm_beeper.cpp platform/box_beeper.cpp ${KESTREL_PLATFORM_SRC}
            ${KESTREL_PANEL_SRC} platform/rc_buttons.cpp
    LIBS ${GFX_LIBRARIES} ${DRM_LIBRARIES} ${CAIRO_LIBRARIES})
kestrel_module(dvr FOLDERS dvr DEPS platform system
    SOURCES dvr/camera_track.cpp dvr/rec_tracks.cpp dvr/h264_cfr.cpp dvr/hevc_repair.cpp dvr/dvr.cpp dvr/dvr_sink.cpp dvr/writer.cpp dvr/mp4.cpp
            dvr/dvr_library.cpp dvr/dvr_recover.cpp dvr/screenshot.cpp)
# The UI's model (ui/): the menu, the HUD's data and what it looks like,
# engine-independent - no GPU, no toolkit. Two engines draw it, each on its
# own GPU path and neither built on the other: the VRX Pro's (hud/, through
# render::Canvas, GLES behind it in render/) and the AR9311s' on LVGL
# (ui_lvgl/, built by cmake/ascent.cmake; listed here so this build's layers
# test keeps it off the VRX Pro's engine).
include(ui/sources.cmake)
kestrel_module(ui FOLDERS ui DEPS system region motion
    SOURCES ${KESTREL_UI_SRC})
target_compile_options(kg_ui PRIVATE -Wall -Wextra -Wpedantic)
# What every receiver's screen menus say alike (Refresh Sync, Calibrate
# Screen), made from what its display reports: headers only.
kestrel_module(screen FOLDERS screen DEPS display ui)
kestrel_module(hud FOLDERS hud icons DEPS ui screen bsp render msp display platform dvr region system
    SOURCES hud/gallery.cpp hud/osd_gallery.cpp hud/osd_screen.cpp
            hud/osd_images.cpp hud/osd_frame.cpp hud/osd_video.cpp hud/osd_radio.cpp hud/osd_menu_rows.cpp hud/osd_calibrate.cpp hud/osd_prompt.cpp hud/osd_keys.cpp hud/osd_ui.cpp
            hud/hud_idle.cpp hud/hud_analog.cpp hud/hud_strip.cpp hud/hud_arena.cpp hud/hud_betaflight.cpp hud/hud_tricks.cpp hud/hud_trick_library.cpp
            hud/osd_channel.cpp hud/osd_analog.cpp hud/osd.cpp hud/hud_canopy.cpp hud/hud_lock.cpp
            hud/hud_menu.cpp hud/vec_icons.cpp hud/bg_video.cpp hud/link_view.cpp hud/analog_rows.cpp
    LIBS kg_version ${GFX_LIBRARIES} ${CAIRO_LIBRARIES} ${DRM_LIBRARIES} ${FFMPEG_LIBRARIES})
kestrel_module(ui_lvgl FOLDERS ui_lvgl DEPS ui)
include(cmake/overlay.cmake)   # the recording's HUD overlay track, both engines
# Every receiver's web server: the DVR recordings over HTTP, for the fpvOS
# Companion (httpd/server.hpp); the AR9311s' build (cmake/ascent.cmake) uses
# it as it is.
kestrel_module(httpd FOLDERS httpd DEPS dvr
    SOURCES httpd/server.cpp)
# The VRX Pro's own on it: the page and its live view.
kestrel_module(web FOLDERS web DEPS hud httpd
    SOURCES web/webstream.cpp)
# app/ holds both mains: main.cpp on the VRX Pro's engine (through web),
# ascent_main.cpp on the AR9311s' LVGL one.
kestrel_module(app FOLDERS app DEPS web radio ui_lvgl analog)
kestrel_module(splash FOLDERS splash DEPS display)

# kestrel-gnd: main and the wiring, on every part.
add_executable(${TARGET} app/main.cpp app/options.cpp app/signals.cpp app/input.cpp app/wiring.cpp
                         radio/bb_sdk_shim.cpp)
target_link_libraries(${TARGET} kg_app kg_version ${GFX_LIBRARIES} ${_ar8030_libs})
if(AR8030_LIB)
    # radio/bb_sdk_shim.cpp overrides get_bb_ioctl_cmdiptlen() inside
    # libar8030_client.so. That only works if the executable exports its
    # dynamic symbols, so this flag is load-bearing, not a debug convenience.
    set_target_properties(${TARGET} PROPERTIES ENABLE_EXPORTS ON)
    target_link_options(${TARGET} PRIVATE -rdynamic)
endif()

# kestrel-splash — tiny standalone DRM/cairo boot splash (no GL/MPP).
# Links only libdrm + cairo.
add_executable(kestrel-splash splash/splash.c display/screen_id.c)
target_link_libraries(kestrel-splash ${DRM_LIBRARIES} ${CAIRO_LIBRARIES} m)

# kestrel-gpio-joystick — GPIO/ADC joystick → uinput mapper for OSD menu
# navigation (libc only; previously built ad hoc outside the build system).
add_executable(kestrel-gpio-joystick bsp/gpio_joystick.c)

if(CMAKE_BUILD_TYPE MATCHES "Debug")
  set(
    CMAKE_C_FLAGS
    "${CMAKE_C_FLAGS} -g -fsanitize=undefined -fsanitize=address"
  )
  target_link_options(${TARGET}
    BEFORE PUBLIC -fsanitize=undefined PUBLIC -fsanitize=address
  )
endif()

# set(
#     CMAKE_C_FLAGS
#     "${CMAKE_C_FLAGS} -O3 -ffast-math -ftree-vectorize"
#   )

# Kept commented for years because kestrel was always deployed by copying the
# binary onto the goggle by hand. Buildroot installs packages with `make
# install`, so without this the package builds and installs nothing - the image
# comes out with no kestrel-gnd at all, and the build still exits 0.
include(GNUInstallDirs)
install(TARGETS ${TARGET} kestrel-splash
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# Unit tests: cmake -DKESTREL_TESTS=ON, then ctest. Each test is one program
# that exits non-zero on a failure, so a cross build's binaries also run on
# the unit as they are.
option(KESTREL_TESTS "Build the unit tests (run them with ctest)" OFF)
if(KESTREL_TESTS)
    enable_testing()
    kestrel_ui_tests()
    # Each part includes only from the parts it is built on (KESTREL_LAYERS).
    string(REPLACE ";" "\n" _layers "${KESTREL_LAYERS}")
    file(WRITE ${PROJECT_BINARY_DIR}/layers.txt "${_layers}\n")
    add_test(NAME layers COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}
             -DLAYERS=${PROJECT_BINARY_DIR}/layers.txt -DNM=${CMAKE_NM} -DLIBDIR=${PROJECT_BINARY_DIR}
             -P ${CMAKE_SOURCE_DIR}/tools/check_layers.cmake)
    # Each key of the settings file declared once (tools/check_settings.cmake).
    add_test(NAME settings_keys COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}
             -P ${CMAKE_SOURCE_DIR}/tools/check_settings.cmake)
    # The radio's video path on a recorded stream, with a fake decoder (not a
    # ctest: it takes the stream as its argument) - see the source. A host
    # check: the PC's HAL.
    if(NOT KESTREL_HAL STREQUAL "rockchip")
        add_executable(video_replay_check tools/test/video_replay_check.cpp radio/bb_sdk_shim.cpp)
        target_link_libraries(video_replay_check kg_radio kg_dvr)
        if(AR8030_LIB)
            set_target_properties(video_replay_check PROPERTIES ENABLE_EXPORTS ON)
        endif()
    endif()
    # The HUD's screens drawn on this machine's GPU, to compare before and
    # after a change to how they are drawn (not a ctest: see the source).
    if(NOT KESTREL_HAL STREQUAL "rockchip")
        add_executable(hud_shot tools/test/hud_shot.cpp)
        target_link_libraries(hud_shot kg_hud kg_radio)   # the camera's modes (radio/ar8030_sky)
    endif()
    # kestrel_test(<name> <part>... [SOURCES <file>...]): tools/test/<name>.cpp,
    # linked to the parts it tests.
    function(kestrel_test name)
        cmake_parse_arguments(T "" "" "SOURCES" ${ARGN})
        add_executable(${name} tools/test/${name}.cpp ${T_SOURCES})
        foreach(_part IN LISTS T_UNPARSED_ARGUMENTS)
            target_link_libraries(${name} kg_${_part})
        endforeach()
        target_link_libraries(${name} pthread)
        add_test(NAME ${name} COMMAND ${name})
    endfunction()
    # Both boxes' facts, whichever this build is for.
    kestrel_test(bsp_test base SOURCES bsp/board.cpp bsp/vrx_pro.cpp bsp/pc.cpp)
    # Every box's supply and beeper, and the reader and beeper they share.
    kestrel_test(board_feedback_test base SOURCES bsp/vrx_pro.cpp bsp/pc.cpp bsp/ascent.cpp bsp/p1_goggle.cpp
                 platform/supply.cpp platform/temperature.cpp platform/pwm_beeper.cpp platform/box_beeper.cpp)
    kestrel_test(hal_test hal)
    kestrel_test(canvas_test render)
    kestrel_test(annexb_test)   # start codes found 16 bytes at a time, as one at a time
    kestrel_test(platform_test platform)
    kestrel_test(rc_buttons_test)   # platform/rc_buttons.hpp's frames and levels: header only
    kestrel_test(battery_alarm_test)
    kestrel_test(air_clock_test radio)
    kestrel_test(display_lock_test)
    kestrel_test(lead_lock_test)      # display/lead_lock.hpp, lock_target.hpp: header only
    kestrel_test(std_modes_test)      # display/kms/std_modes.h: header only
    kestrel_test(edid_caps_test)      # display/kms/edid_caps.h: header only
    kestrel_test(sync_verified_test)  # display/sync_verified.hpp: header only
    kestrel_test(rows_race_test)      # display/rows_race.hpp: header only
    kestrel_test(race_next_test)      # display/race_next.hpp: header only
    kestrel_test(calibration_test)  # display/calibration.hpp: header only
    kestrel_test(refresh_sync_menu_test)  # screen/refresh_sync_menu.hpp: header only
    kestrel_test(ascent_board_test)     # bsp/ascent_board.hpp: header only
    kestrel_test(gallery_stats_test ui)
    kestrel_test(link_view_test hud)
    # The DVR recordings over HTTP: the HUD sidecar, CORS for the fpvOS Companion.
    kestrel_test(web_dvr_test httpd)
    # A picture of the screen for the Companion: the pixels, the one picture's states.
    kestrel_test(screenshot_test dvr)
    # The analog receiver: its menu rows, its channel plan, its side of the
    # box (a stand-in system: no radio, /sys or /proc) and the kept mode.
    kestrel_test(analog_rows_test hud)
    kestrel_test(analog_channels_test)
    kestrel_test(picture_seen_test)   # analog/picture_seen.hpp: header only
    kestrel_test(analog_receiver_test analog)
    target_link_options(analog_receiver_test PRIVATE -Wl,--wrap=aa_field_chroma)   # the fields' colour, the test's
    kestrel_test(power_test)   # system/air/power.hpp: header only
    kestrel_test(uplink_power_test)   # system/gnd/uplink_power.hpp: header only
    kestrel_test(ar8030_policy_test base)   # the saved RF policy both launchers load
    kestrel_test(bus_test base)
    kestrel_test(settings_test base)
    kestrel_test(hevc_repair_test dvr)
    kestrel_test(dvr_split_test dvr base)
    kestrel_test(rec_unified_test dvr base)   # the unified recording: GPMF + JSON tracks, recovery
    kestrel_test(overlay_recording_test dvr ui base)   # the overlay track's encoder follows REC, both receivers
    kestrel_test(strips_recording_test dvr base)   # STREAM recordings from the joined strips: the screen first, no air switch
    kestrel_test(recording_number_test dvr ui)   # recordings made with no clock keep their order   # a new file when the stream's parameter sets change (fpvOS#35)
    kestrel_test(model_test radio)
    kestrel_test(mode_pick_test)
    kestrel_test(sky_modes_test radio)   # the modes an air unit lists (its info's modes=)
    kestrel_test(start_code_test radio)  # the split of the radio's video into NALs
    # The strip joiner with RGA and the DRM device stubbed (see the source).
    kestrel_test(strip_joiner_test SOURCES hal/rockchip/rga_strips.cpp)
    target_compile_definitions(strip_joiner_test PRIVATE USE_RGA)
    target_include_directories(strip_joiner_test PRIVATE ${DRM_INCLUDE_DIRS})
    # base/sd_log.cpp first: the order in which the old exit crash showed
    # every time (see the test's header).
    add_executable(sd_log_test base/sd_log.cpp tools/test/sd_log_test.cpp)
    target_link_libraries(sd_log_test pthread)
    add_test(NAME sd_log_test COMMAND sd_log_test)
    kestrel_test(imu_stream_test motion radio)
    kestrel_test(tricks_test motion)
    kestrel_test(msp_telem_test msp)
    kestrel_test(msp_osd_hide_test msp)
    kestrel_test(msp_osd_idle_test msp)   # set_idle: the idle screen clears the canvas
    kestrel_test(msp_osd_lq_test msp)
    kestrel_test(msp_osd_fcimu_test msp)
    kestrel_test(msp_osd_sticks_test msp)
endif()

# Benchmarks: cmake -DKESTREL_BENCH=ON. bus_bench replays a recorded stream
# through today's video and state paths and through base/bus.hpp's, and prints
# what each costs the radio thread (see its header).
option(KESTREL_BENCH "Build the benchmarks" OFF)
if(KESTREL_BENCH)
    add_executable(bus_bench tools/bench/bus_bench.cpp)
    target_link_libraries(bus_bench pthread)
endif()
