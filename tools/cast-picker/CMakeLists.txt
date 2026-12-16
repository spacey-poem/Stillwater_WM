cmake_minimum_required(VERSION 3.20)
project(stillwater-cast-picker LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# Shared with the plugin: the JSON writer (header only).
if(NOT TARGET sw_util)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
endif()

add_executable(stillwater-cast-picker main.cpp)
target_link_libraries(stillwater-cast-picker PRIVATE sw::util)
target_compile_options(stillwater-cast-picker PRIVATE -Wall -Wextra)
install(TARGETS stillwater-cast-picker RUNTIME DESTINATION bin)
