# The interface layer in a process of its own (docs/split-plan.md):
#   cmake -S plugin/split -B build/split && cmake --build build/split
cmake_minimum_required(VERSION 3.16)
project(stillwater-split LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
add_compile_options(-Wall -Wextra)
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../include)

# The process (process.cpp) and the core's side of it, a plugin (relay.cpp); wire.hpp is between them.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SPLIT_GPU REQUIRED IMPORTED_TARGET egl glesv2 gbm libdrm)
# (`stillwater-interface` is the plugin's own target in the main build.)
add_executable(interface-process process.cpp canvas.cpp)
set_target_properties(interface-process PROPERTIES OUTPUT_NAME stillwater-interface ENABLE_EXPORTS ON)
target_link_libraries(interface-process PRIVATE ${CMAKE_DL_LIBS} PkgConfig::SPLIT_GPU)

# A person's own process, when the core is the display manager (person.hpp).
add_executable(person-process person.cpp)
set_target_properties(person-process PROPERTIES OUTPUT_NAME stillwater-person)

add_library(relay MODULE relay.cpp)
set_target_properties(relay PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(relay PRIVATE -fno-gnu-unique)
endif()

if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    return()  # the rest is for tests: from here only
endif()

# In the process's place, to say wild things (scripts/probe/split.sh).
add_executable(hostile hostile.cpp)

# Counts what passes between the core and an interface layer (scripts/probe/split_count.sh).
add_library(count MODULE count.cpp)
set_target_properties(count PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(count PRIVATE -fno-gnu-unique)
endif()
target_link_libraries(count PRIVATE ${CMAKE_DL_LIBS})
