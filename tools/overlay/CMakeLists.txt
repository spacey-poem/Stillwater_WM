cmake_minimum_required(VERSION 3.20)
project(stillwater-overlay LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# Shared with the plugin: the JSON reader and writer (header only).
if(NOT TARGET sw_util)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
endif()

add_executable(stillwater-overlay main.cpp)
target_link_libraries(stillwater-overlay PRIVATE sw::util)
target_compile_options(stillwater-overlay PRIVATE -Wall -Wextra)
install(TARGETS stillwater-overlay RUNTIME DESTINATION bin)
