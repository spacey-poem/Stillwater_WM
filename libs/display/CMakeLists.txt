find_package(Threads REQUIRED)

add_library(sw_display STATIC
    display/adaptive_brightness.cpp
    display/backlight_model.cpp
    display/color_adjust.cpp
    display/ddc.cpp
    display/monitor_brightness.cpp
)
add_library(sw::display ALIAS sw_display)
sw_apply_lib_defaults(sw_display)

target_include_directories(sw_display PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${SW_PLUGIN_INCLUDE_DIR})
target_link_libraries(sw_display PUBLIC sw::util Threads::Threads)

if(BUILD_TESTING OR MYSHELL_TESTS)
    add_executable(ddc_test tests/ddc_test.cpp display/ddc.cpp display/monitor_brightness.cpp)
    target_include_directories(ddc_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ddc_test PRIVATE sw::util Threads::Threads)
    target_compile_options(ddc_test PRIVATE -Wall -Wextra)
    set_target_properties(ddc_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME ddc COMMAND ddc_test)
endif()
