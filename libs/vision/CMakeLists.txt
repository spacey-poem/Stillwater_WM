# Vision for automation (scroll capture now; the UI map later): row hashes,
# edges, flat-region segmentation, vertical registration, stitching. Plain C++.
add_library(sw_vision STATIC
    vision/frame.cpp
    vision/segment.cpp
    vision/scroll.cpp
)
add_library(sw::vision ALIAS sw_vision)
sw_apply_lib_defaults(sw_vision)
target_include_directories(sw_vision PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

if(BUILD_TESTING OR MYSHELL_TESTS)
    add_executable(vision_test tests/vision_test.cpp)
    target_link_libraries(vision_test PRIVATE sw::vision)
    target_compile_options(vision_test PRIVATE -Wall -Wextra)
    set_target_properties(vision_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME vision COMMAND vision_test)
endif()
