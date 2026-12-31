# Lightweight theme & motion primitives (no Skia dependency; shared with tools/lock).
# OBJECT library so tools/lock can supply its own read-only theme_shim.cpp and
# downstream targets never hit static-archive ordering issues with sw::util.
add_library(sw_theme OBJECT
    ui/bar_theme.cpp
    ui/style.cpp
    ui/motion.cpp
    ../util/util/window_buttons.cpp  # what bar_theme.cpp reads the layout with: not everyone who takes the theme links sw::util (the lock)
    ui/kit/palette.cpp
)
add_library(sw::theme ALIAS sw_theme)
sw_apply_lib_defaults(sw_theme)
target_include_directories(sw_theme PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../util)

# The UI kit: what the apps and the shell share (optional if Skia is not installed). The shell's own
# UI is libs/shell_ui.
set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Skia install prefix (scripts/skia-build.sh)")
find_package(Skia CONFIG QUIET PATHS "${MYSHELL_SKIA_DIR}" NO_DEFAULT_PATH)

if(Skia_FOUND)
    message(STATUS "stillwater ui: Skia m${Skia_VERSION} from ${MYSHELL_SKIA_DIR}")
    set(MYSHELL_SKIA_RPATH "${Skia_LIBRARY_DIR}" CACHE PATH "RPATH for Skia's shared libraries")

    add_library(sw_ui_kit STATIC
        ui/draw_util.cpp
        ui/glass_panel.cpp
        ui/picture.cpp
        ui/skia_gpu.cpp
        ui/font_fallback.cpp
        ui/kit/access.cpp
        ui/kit/focus_map.cpp
        ui/kit/key_nav.cpp
        ui/kit/controls.cpp
        ui/kit/frame_damage.cpp
        ui/kit/fx.cpp
        ui/kit/glyphs.cpp
        ui/kit/icon.cpp
        ui/kit/lottie_glyphs.cpp
        ui/kit/lottie_state_glyphs.cpp
        ui/kit/media.cpp
        ui/kit/menu.cpp
        ui/kit/paint.cpp
        ui/kit/state_glyph.cpp
        ui/kit/text_area.cpp
        ui/kit/touch_hand.cpp
        ui/kit/ui.cpp
        ui/kit/window_chrome.cpp
        ui/style_choice.cpp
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

    # A kit window on the accessibility bus (ui/a11y): its own library too, for programs with a
    # window of their own. Needs libsystemd
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SW_A11Y_SDBUS QUIET IMPORTED_TARGET libsystemd)
    endif()
    if(SW_A11Y_SDBUS_FOUND)
        add_library(sw_ui_a11y STATIC ui/a11y/access_server.cpp ui/a11y/access_window.cpp)
        add_library(sw::ui_a11y ALIAS sw_ui_a11y)
        sw_apply_lib_defaults(sw_ui_a11y)
        target_link_libraries(sw_ui_a11y PUBLIC sw::ui_kit PRIVATE PkgConfig::SW_A11Y_SDBUS)
    endif()

    # Files' and the shell's thumbnails: its own library, as it needs the services
    add_library(sw_ui_thumbnail STATIC ui/thumbnail.cpp)
    add_library(sw::ui_thumbnail ALIAS sw_ui_thumbnail)
    sw_apply_lib_defaults(sw_ui_thumbnail)
    target_link_libraries(sw_ui_thumbnail PUBLIC sw::ui_kit sw::services sw::util)
else()
    message(STATUS "stillwater ui: no Skia in ${MYSHELL_SKIA_DIR}: no Skia UI")
endif()

if(BUILD_TESTING OR MYSHELL_TESTS)
    if(TARGET sw::ui_kit)
        add_executable(kit_ripple_test tests/kit_ripple_test.cpp)
        target_link_libraries(kit_ripple_test PRIVATE sw::ui_kit)
        target_compile_options(kit_ripple_test PRIVATE -Wall -Wextra)
        set_target_properties(kit_ripple_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_ripple COMMAND kit_ripple_test)

        add_executable(slider_origin_test tests/slider_origin_test.cpp)
        target_link_libraries(slider_origin_test PRIVATE sw::ui_kit)
        target_compile_options(slider_origin_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
        set_target_properties(slider_origin_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_slider_origin COMMAND slider_origin_test)

        add_executable(style_test tests/style_test.cpp)
        target_link_libraries(style_test PRIVATE sw::ui_kit)
        target_compile_definitions(style_test PRIVATE SW_STYLES="${CMAKE_CURRENT_SOURCE_DIR}/../../data/styles")
        target_compile_options(style_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
        set_target_properties(style_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_style COMMAND style_test)

        add_executable(access_test tests/access_test.cpp)
        target_link_libraries(access_test PRIVATE sw::ui_kit)
        target_compile_options(access_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
        set_target_properties(access_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_access COMMAND access_test)

        add_executable(focus_map_test tests/focus_map_test.cpp)
        target_link_libraries(focus_map_test PRIVATE sw::ui_kit)
        target_compile_options(focus_map_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
        set_target_properties(focus_map_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_focus_map COMMAND focus_map_test)

        add_executable(state_glyph_test tests/state_glyph_test.cpp)
        target_link_libraries(state_glyph_test PRIVATE sw::ui_kit)
        target_compile_options(state_glyph_test PRIVATE -Wall -Wextra)
        set_target_properties(state_glyph_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_state_glyph COMMAND state_glyph_test)

        add_executable(terminal_test tests/terminal_test.cpp)
        target_link_libraries(terminal_test PRIVATE sw::ui_terminal)
        set_target_properties(terminal_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME kit_terminal COMMAND terminal_test)
        add_executable(vterm_resize_test tests/vterm_resize_test.cpp)
        target_link_libraries(vterm_resize_test PRIVATE vterm)
        set_target_properties(vterm_resize_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME vterm_resize COMMAND vterm_resize_test)

        add_executable(icon_glyph_test tests/icon_glyph_test.cpp)
        target_link_libraries(icon_glyph_test PRIVATE sw::ui_kit)
        target_compile_definitions(icon_glyph_test PRIVATE SW_REPO_FONT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../data/fonts")
        target_compile_options(icon_glyph_test PRIVATE -Wall -Wextra)
        set_target_properties(icon_glyph_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME icon_glyph COMMAND icon_glyph_test)

        add_executable(bidi_wrap_test tests/bidi_wrap_test.cpp)
        target_link_libraries(bidi_wrap_test PRIVATE sw::ui_kit)
        target_compile_definitions(bidi_wrap_test PRIVATE SW_REPO_FONT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../data/fonts")
        target_compile_options(bidi_wrap_test PRIVATE -Wall -Wextra)
        set_target_properties(bidi_wrap_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME bidi_wrap COMMAND bidi_wrap_test)
    endif()
endif()
