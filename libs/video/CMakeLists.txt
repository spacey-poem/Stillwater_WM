add_library(sw_video STATIC
    video/mpv_api.cpp
    video/player.cpp
    video/player_prefs.cpp
    video/thumbs.cpp
)
add_library(sw::video ALIAS sw_video)
sw_apply_lib_defaults(sw_video)

target_include_directories(sw_video PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sw_video PUBLIC sw::util ${CMAKE_DL_LIBS})
