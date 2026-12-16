# The coastline wallpaper generator (Skia). Plugin-safe defaults so the desktop can link it later.
set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Skia install prefix (scripts/skia-build.sh)")
find_package(Skia CONFIG QUIET PATHS "${MYSHELL_SKIA_DIR}" NO_DEFAULT_PATH)
if(Skia_FOUND)
    add_library(sw_wallpaper STATIC
        wallpaper/coast.cpp
        wallpaper/coast_paint.cpp
        wallpaper/settings.cpp
    )
    add_library(sw::wallpaper ALIAS sw_wallpaper)
    sw_apply_lib_defaults(sw_wallpaper)
    target_include_directories(sw_wallpaper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(sw_wallpaper PUBLIC Skia::skia PRIVATE sw::util)
endif()
