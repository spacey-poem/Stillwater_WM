cmake_minimum_required(VERSION 3.20)
project(stillwater-account-agent LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# Shared with the plugin: the mirror rules (util/account_mirror.hpp, header only) and services.
if(NOT TARGET sw_util)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
# The plugin's own notification daemon, run on this account's bus (docs/second-account.md).
add_executable(stillwater-account-agent main.cpp)
target_link_libraries(stillwater-account-agent PRIVATE sw::services sw::util PkgConfig::SYSTEMD pthread)
target_compile_options(stillwater-account-agent PRIVATE -Wall -Wextra)
install(TARGETS stillwater-account-agent RUNTIME DESTINATION bin)
