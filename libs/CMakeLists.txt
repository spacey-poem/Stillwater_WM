cmake_minimum_required(VERSION 3.16)

# Shared C++20 / hot-reload-safe defaults for all static shell libraries.
# Every library linked into the hot-reloaded plugin must use hidden visibility
# and -fno-gnu-unique (on GCC) so dlclose() can cleanly unload old versions.
function(sw_apply_lib_defaults target)
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(${target} PRIVATE -fno-gnu-unique)
    endif()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
endfunction()

get_filename_component(SW_PLUGIN_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../plugin/include" ABSOLUTE)
get_filename_component(SW_LOCK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../tools/lock" ABSOLUTE)

add_subdirectory(util)
add_subdirectory(speech)
add_subdirectory(net)
add_subdirectory(services)
add_subdirectory(display)
add_subdirectory(video)
add_subdirectory(ui)
add_subdirectory(shell_ui)
add_subdirectory(wallpaper)
add_subdirectory(plugins)
