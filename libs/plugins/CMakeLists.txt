# Third-party plugin packages (docs/plugins.md): manifests, the enabled list, settings files.
# No plugin code runs here; hosts link libstillwater_wasm for that.
add_library(sw_plugins STATIC
    plugins/image.cpp
    plugins/lang_config.cpp
    plugins/package.cpp
    plugins/signature.cpp
    plugins/storage_client.cpp
)
add_library(sw::plugins ALIAS sw_plugins)
sw_apply_lib_defaults(sw_plugins)
target_include_directories(sw_plugins PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sw_plugins PUBLIC sw::util PRIVATE ${CMAKE_DL_LIBS})

# stillwater-pkg: pack, inspect and install package images (plugins/image.hpp).
add_executable(stillwater-pkg tools/stillwater-pkg.cpp)
target_link_libraries(stillwater-pkg PRIVATE sw::plugins)

if(BUILD_TESTING)
    add_executable(plugin_package_test tests/package_test.cpp)
    target_link_libraries(plugin_package_test PRIVATE sw::plugins)
    add_test(NAME plugin_package COMMAND plugin_package_test)
endif()

# What plugins draw with on the kit (plugins/draw.hpp): shared by the interface layer, stillwater-app
# and Settings. Calls the swr_* functions: the host provides them (linked, or swr_dl's forwarders).
if(TARGET sw::ui_kit)
    add_library(sw_plugin_draw STATIC plugins/draw.cpp)
    add_library(sw::plugin_draw ALIAS sw_plugin_draw)
    sw_apply_lib_defaults(sw_plugin_draw)
    target_include_directories(sw_plugin_draw PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../../crates/plugin-runtime/include)
    target_link_libraries(sw_plugin_draw PUBLIC sw::plugins sw::ui_kit)
endif()
