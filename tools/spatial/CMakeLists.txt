# stillwater-spatial: what a window plays, heard from its side of the screen (docs/spatial-audio-plan.md).
cmake_minimum_required(VERSION 3.20)
project(stillwater-spatial LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(SPATIAL_PW IMPORTED_TARGET libpipewire-0.3)
if(NOT SPATIAL_PW_FOUND)
    message(STATUS "stillwater-spatial: no libpipewire-0.3, not built (sound doesn't follow windows)")
    return()
endif()
set(SPATIAL_LIB ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/spatial)
add_library(sw_spatial STATIC ${SPATIAL_LIB}/spatial/ears.cpp ${SPATIAL_LIB}/spatial/phones.cpp)
target_include_directories(sw_spatial PUBLIC ${SPATIAL_LIB})
# Plain loops: the compiler makes them SIMD only when sums may be reordered. Most of -ffast-math, not all:
# with all of it GCC defines __FAST_MATH__ and glibc sends sin/cos to libmvec, which the release can't count
# on (-ffinite-math-only is the part left out).
target_compile_options(sw_spatial PRIVATE -O3 -fno-math-errno -funsafe-math-optimizations
    -fno-signed-zeros -fno-trapping-math -fcx-limited-range -Wall -Wextra)
target_link_libraries(sw_spatial PUBLIC ${CMAKE_DL_LIBS})
add_executable(stillwater-spatial main.cpp)
target_link_libraries(stillwater-spatial PRIVATE PkgConfig::SPATIAL_PW sw_spatial)
add_executable(spatial_phones_test phones_test.cpp)
target_link_libraries(spatial_phones_test PRIVATE sw_spatial)
enable_testing()
add_test(NAME spatial_phones COMMAND spatial_phones_test)
# spa's headers are C, with what C++ warns of.
target_compile_options(stillwater-spatial PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-pedantic)
install(TARGETS stillwater-spatial RUNTIME DESTINATION bin)
