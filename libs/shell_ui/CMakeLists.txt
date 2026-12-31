# The shell's own UI: what the interface layer (plugin/stillwater) draws and nothing else does. What the
# apps share with it, the kit, is libs/ui. A library a group, so that a group can only use what it names here:
#
#   base      popouts' motion and glass (hero, emerge, popout_frame), drags, app icons, frames
#   bar       the bars and what hangs from them: status icons, tray, control menu, menus, dock
#   popouts   calendar and timers, media, widgets
#   launcher  the launcher, the command palette, the window switcher
#   desktop   prompts   capture
#
# The kit (libs/ui) never includes any of this, nor does a group one that is above it.
if(NOT TARGET sw::ui_kit)
    return()
endif()

function(sw_shell_group name)
    cmake_parse_arguments(G "" "" "SOURCES;USES" ${ARGN})
    list(TRANSFORM G_SOURCES PREPEND "shell_ui/${name}/")
    list(TRANSFORM G_USES PREPEND "sw::shell_")
    add_library(sw_shell_${name} STATIC ${G_SOURCES})
    add_library(sw::shell_${name} ALIAS sw_shell_${name})
    sw_apply_lib_defaults(sw_shell_${name})
    target_include_directories(sw_shell_${name} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${SW_PLUGIN_INCLUDE_DIR})
    target_link_libraries(sw_shell_${name} PUBLIC ${G_USES} sw::ui_thumbnail sw::ui_kit sw::services sw::util)
endfunction()

sw_shell_group(base SOURCES
    app_icons.cpp carry_icon.cpp dnd.cpp emerge.cpp frame_style.cpp glass_still.cpp hero.cpp popout_frame.cpp popout_keys.cpp
    window_frame.cpp)
sw_shell_group(bar USES base SOURCES
    color_observer.cpp control_popout.cpp dock_menu.cpp icon_menu.cpp menu_pill.cpp shortcut_menu.cpp shortcuts_popout.cpp sidebar.cpp
    status_glyphs.cpp topbar.cpp tray_icon.cpp tray_menu.cpp water.cpp)
sw_shell_group(popouts USES base SOURCES
    calendar_popout.cpp calendar_timers.cpp media_popout.cpp timer_rules.cpp widgets_popout.cpp)
sw_shell_group(launcher USES base bar popouts SOURCES
    command_palette.cpp start_panel.cpp switcher_ui.cpp)
sw_shell_group(desktop USES base SOURCES desktop.cpp)
sw_shell_group(prompts USES base SOURCES
    agent_card.cpp agent_pill.cpp builtin_display_osd.cpp critical_overlay.cpp modifier_hint.cpp osk_emoji.cpp osk_keys.cpp on_screen_keyboard.cpp notify_ui.cpp polkit_ui.cpp session_end.cpp)
sw_shell_group(capture USES base SOURCES
    screencast.cpp screenshot.cpp scroll_capture.cpp shot_render.cpp)

set_source_files_properties(shell_ui/bar/color_observer.cpp PROPERTIES COMPILE_OPTIONS "-fno-rtti")

# All of it, for the interface layer.
add_library(sw_shell_ui INTERFACE)
add_library(sw::shell_ui ALIAS sw_shell_ui)
target_link_libraries(sw_shell_ui INTERFACE
    sw::shell_launcher sw::shell_desktop sw::shell_prompts sw::shell_capture sw::shell_popouts
    sw::shell_bar sw::shell_base)

if(BUILD_TESTING OR MYSHELL_TESTS)
    function(sw_shell_test name group)
        add_executable(${name}_test tests/${name}_test.cpp)
        target_link_libraries(${name}_test PRIVATE sw::shell_${group})
        target_compile_options(${name}_test PRIVATE -Wall -Wextra)
        set_target_properties(${name}_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME ${name} COMMAND ${name}_test)
    endfunction()
    sw_shell_test(timer_rules popouts)
    sw_shell_test(desktop_picker desktop)
    sw_shell_test(start_panel launcher)
    sw_shell_test(tray_icon bar)
    sw_shell_test(osk_keys prompts)
endif()
