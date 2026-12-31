cmake_minimum_required(VERSION 3.20)
project(stillwater-settingsd LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET libsystemd libcurl sqlite3 freetype2 harfbuzz)

# Shared with the plugin: the sd-bus helpers, account/file attribution, and the JSON reader.
if(NOT TARGET sw_util)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
endif()

set(CORE_SOURCES util.cpp loop.cpp conf_file.cpp store.cpp wire.cpp qvariant.cpp timer_engine.cpp)
add_library(settingsd-core STATIC ${CORE_SOURCES})
target_include_directories(settingsd-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(settingsd-core PUBLIC sw::util sw::services)
target_compile_options(settingsd-core PUBLIC -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

add_executable(stillwater-settingsd main.cpp daemon.cpp bus.cpp server.cpp wm_client.cpp owners.cpp
    svc/net_usage.cpp svc/transfer_hold.cpp svc/low_battery.cpp svc/screensaver.cpp svc/sound.cpp
    svc/startup_apps.cpp svc/energy.cpp svc/energy_model.cpp svc/fan.cpp svc/timers.cpp svc/appearance.cpp svc/icon_theme.cpp svc/files.cpp svc/cleanup.cpp svc/timezone.cpp svc/window_buttons.cpp
    browser_history.cpp)
target_link_libraries(stillwater-settingsd PRIVATE settingsd-core sw::net sw::plugins PkgConfig::DEPS Threads::Threads)
install(TARGETS stillwater-settingsd RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
    add_executable(settingsd-test tests/settingsd_test.cpp svc/energy_model.cpp)
    target_link_libraries(settingsd-test PRIVATE settingsd-core)
    add_test(NAME settingsd COMMAND settingsd-test)
endif()
