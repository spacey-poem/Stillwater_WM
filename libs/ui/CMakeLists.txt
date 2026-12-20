# Lightweight theme & motion primitives (no Skia dependency; shared with tools/lock).
# OBJECT library so tools/lock can supply its own read-only theme_shim.cpp and
# downstream targets never hit static-archive ordering issues with sw::util.
add_library(sw_theme OBJECT
    ui/bar_theme.cpp
    ui/motion.cpp
    ui/kit/palette.cpp
)
add_library(sw::theme ALIAS sw_theme)
sw_apply_lib_defaults(sw_theme)
target_include_directories(sw_theme PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../util)

# Skia UI kit & shell UI (optional if Skia is not installed).
set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Skia install prefix (scripts/skia-build.sh)")
find_package(Skia CONFIG QUIET PATHS "${MYSHELL_SKIA_DIR}" NO_DEFAULT_PATH)

if(Skia_FOUND)
    message(STATUS "stillwater ui: Skia m${Skia_VERSION} from ${MYSHELL_SKIA_DIR}")
    set(MYSHELL_SKIA_RPATH "${Skia_LIBRARY_DIR}" CACHE PATH "RPATH for Skia's shared libraries")

    add_library(sw_ui_kit STATIC
        ui/draw_util.cpp
        ui/skia_gpu.cpp
        ui/font_fallback.cpp
        ui/kit/controls.cpp
        ui/kit/frame_damage.cpp
        ui/kit/fx.cpp
        ui/kit/glyphs.cpp
        ui/kit/icon.cpp
        ui/kit/lottie_glyphs.cpp
        ui/kit/media.cpp
        ui/kit/menu.cpp
        ui/kit/paint.cpp
        ui/kit/scroll_box.cpp
        ui/kit/text_area.cpp
        ui/kit/ui.cpp
    )
    add_library(sw::ui_kit ALIAS sw_ui_kit)
    sw_apply_lib_defaults(sw_ui_kit)
    set_source_files_properties(ui/kit/frame_damage.cpp ui/font_fallback.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
    target_include_directories(sw_ui_kit PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${SW_PLUGIN_INCLUDE_DIR})
    target_compile_definitions(sw_ui_kit PUBLIC
        MYSHELL_HAVE_SKIA
    )
    find_library(SW_FONTCONFIG_LIB fontconfig REQUIRED)
    target_link_libraries(sw_ui_kit PUBLIC
        sw::theme
        sw::util
        Skia::skia
        Skia::skshaper
        Skia::skunicode
        Skia::skottie
        Skia::svg
        ${SW_FONTCONFIG_LIB}
    )

    # The kit's terminal (ui/kit/terminal.hpp) on the vendored libvterm: its own library, so only
    # programs that show a terminal link it (never the hot-reloaded interface layer)
    if(NOT TARGET vterm)
        add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/libvterm ${CMAKE_CURRENT_BINARY_DIR}/vterm)
    endif()
    add_library(sw_ui_terminal STATIC ui/kit/terminal.cpp)
    add_library(sw::ui_terminal ALIAS sw_ui_terminal)
    sw_apply_lib_defaults(sw_ui_terminal)
    target_link_libraries(sw_ui_terminal PUBLIC sw::ui_kit PRIVATE vterm)

    add_library(sw_ui STATIC
        ui/app_icons.cpp
        ui/builtin_display_osd.cpp
        ui/modifier_hint.cpp
        ui/calendar_popout.cpp
        ui/calendar_timers.cpp
        ui/carry_icon.cpp
        ui/color_observer.cpp
        ui/command_palette.cpp
        ui/control_popout.cpp
        ui/critical_overlay.cpp
        ui/desktop.cpp
        ui/dnd.cpp
        ui/dock_menu.cpp
        ui/hero.cpp
        ui/emerge.cpp
        ui/popout_frame.cpp
        ui/media_popout.cpp
        ui/menu_pill.cpp
        ui/notify_ui.cpp
        ui/polkit_ui.cpp
        ui/screencast.cpp
        ui/scroll_capture.cpp
        ui/screenshot.cpp
        ui/screenshot_menu.cpp
        ui/session_end.cpp
        ui/shot_render.cpp
        ui/sidebar.cpp
        ui/frame_style.cpp
        ui/start_panel.cpp
        ui/switcher_ui.cpp
        ui/thumbnail.cpp
        ui/timer_rules.cpp
        ui/topbar.cpp
        ui/tray_icon.cpp
        ui/tray_menu.cpp
        ui/video_controls.cpp
        ui/widgets_popout.cpp
        ui/window_frame.cpp
        ui/xp/stage.cpp
        ui/water.cpp
    )
    add_library(sw::ui ALIAS sw_ui)
    sw_apply_lib_defaults(sw_ui)
    set_source_files_properties(ui/color_observer.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")
    target_include_directories(sw_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${SW_PLUGIN_INCLUDE_DIR})
    target_link_libraries(sw_ui PUBLIC sw::ui_kit sw::services sw::util)
else()
    message(STATUS "stillwater ui: no Skia in ${MYSHELL_SKIA_DIR}: no Skia UI")
endif()

if(BUILD_TESTING OR MYSHELL_TESTS)
    add_executable(timer_rules_test
        tests/timer_rules_test.cpp
        ui/timer_rules.cpp
    )
    target_include_directories(timer_rules_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(timer_rules_test PRIVATE sw::util)
    target_compile_options(timer_rules_test PRIVATE -Wall -Wextra)
    set_target_properties(timer_rules_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME timer_rules COMMAND timer_rules_test)

    if(TARGET sw::ui_kit)
        add_executable(kit_ripple_test tests/kit_ripple_test.cpp)
        target_link_libraries(kit_ripple_test PRIVATE sw::ui_kit)
        target_compile_options(kit_ripple_test PRIVATE -Wall -Wextra)
        set_target_properties(kit_ripple_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_ripple COMMAND kit_ripple_test)

        add_executable(scroll_box_test tests/scroll_box_test.cpp)
        target_link_libraries(scroll_box_test PRIVATE sw::ui_kit)
        target_compile_options(scroll_box_test PRIVATE -Wall -Wextra)
        set_target_properties(scroll_box_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_scroll_box COMMAND scroll_box_test)

        add_executable(terminal_test tests/terminal_test.cpp)
        target_link_libraries(terminal_test PRIVATE sw::ui_terminal)
        set_target_properties(terminal_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_terminal COMMAND terminal_test)

        add_executable(desktop_picker_test tests/desktop_picker_test.cpp)
        target_link_libraries(desktop_picker_test PRIVATE sw::ui)
        target_compile_options(desktop_picker_test PRIVATE -Wall -Wextra)
        set_target_properties(desktop_picker_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME desktop_picker COMMAND desktop_picker_test)

        add_executable(start_panel_test tests/start_panel_test.cpp)
        target_link_libraries(start_panel_test PRIVATE sw::ui)
        target_compile_options(start_panel_test PRIVATE -Wall -Wextra)
        set_target_properties(start_panel_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME start_panel COMMAND start_panel_test)

        add_executable(bidi_wrap_test tests/bidi_wrap_test.cpp)
        target_link_libraries(bidi_wrap_test PRIVATE sw::ui_kit)
        target_compile_definitions(bidi_wrap_test PRIVATE SW_REPO_FONT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../data/fonts")
        target_compile_options(bidi_wrap_test PRIVATE -Wall -Wextra)
        set_target_properties(bidi_wrap_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME bidi_wrap COMMAND bidi_wrap_test)
    endif()
endif()
