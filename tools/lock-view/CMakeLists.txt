# stillwater-lock-view: a lock screen package's lock part (lock.wasm) in a process of its own, started by the lock
# (docs/plugins.md "Lock screens"; protocol.md). Built from the top-level CMakeLists only (it needs sw::plugin_draw).
find_package(PkgConfig REQUIRED)
pkg_check_modules(LOCKVIEW_DEPS REQUIRED IMPORTED_TARGET egl glesv2)
set(_ext ${CMAKE_CURRENT_SOURCE_DIR}/../../plugin/stillwater)
add_executable(stillwater-lock-view main.cpp confine.cpp target.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../app-host/compiled.cpp ${_ext}/ext/swr_dl.cpp)
target_include_directories(stillwater-lock-view PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${_ext}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../crates/plugin-runtime/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../plugin/include)
target_compile_definitions(stillwater-lock-view PRIVATE MYSHELL_WASM_LIB="${MYSHELL_WASM_LIB}")
target_compile_options(stillwater-lock-view PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-unused-parameter;-Wno-missing-field-initializers>)
target_link_libraries(stillwater-lock-view PRIVATE sw::plugin_draw sw::plugins sw::ui_kit sw::util PkgConfig::LOCKVIEW_DEPS ${CMAKE_DL_LIBS})
# install.sh's rpath is written for bin/; this one sits beside the lock, in lib/stillwater-core/bin/.
string(REPLACE "$ORIGIN/../lib/" "$ORIGIN/../../" _lockview_rpath "${MYSHELL_SKIA_RPATH}")
set_target_properties(stillwater-lock-view PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "${_lockview_rpath}")

if(BUILD_TESTING OR MYSHELL_TESTS)
    add_executable(confine_test tests/confine_test.cpp confine.cpp)
    target_include_directories(confine_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(confine_test PRIVATE pthread)
    set_target_properties(confine_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME lock_view_confine COMMAND confine_test)
endif()
