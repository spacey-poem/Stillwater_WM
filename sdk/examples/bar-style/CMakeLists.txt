# The Pill bar style (pill_style.cpp) as an installable .so, built with the tree (it needs sw::ui).
# Install by hand: cp build/sdk/examples/bar-style/pill_bar_style.so ~/.local/share/stillwater/bar-styles/
#
# A style .so runs inside the interface layer, which hides every symbol but myshell_module_init:
# it links its own copy of the kit (sw::ui, static) and shares libskia.so with it. Keep RTTI on
# (the host dynamic_casts bars) and hide everything but stillwater_bar_style_create.
add_library(pill_bar_style MODULE pill_style.cpp)
set_target_properties(pill_bar_style PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(pill_bar_style PRIVATE ${CMAKE_SOURCE_DIR}/plugin/include)
target_link_libraries(pill_bar_style PRIVATE sw::ui)
target_link_options(pill_bar_style PRIVATE -Wl,--exclude-libs,ALL)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(pill_bar_style PRIVATE -fno-gnu-unique)
endif()
