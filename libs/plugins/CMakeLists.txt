# Third-party plugin packages (docs/plugins.md): manifests, the enabled list, settings files.
# No plugin code runs here; hosts link libstillwater_wasm for that.
add_library(sw_plugins STATIC
    plugins/checked_code.cpp
    plugins/downloads.cpp
    plugins/feeds.cpp
    plugins/image.cpp
    plugins/lang_config.cpp
    plugins/net_name.cpp
    plugins/net_rule.cpp
    plugins/package.cpp
    plugins/personal_words.cpp
    plugins/signature.cpp
    plugins/storage_client.cpp
    plugins/sealed_settings.cpp
)
add_library(sw::plugins ALIAS sw_plugins)
sw_apply_lib_defaults(sw_plugins)
target_include_directories(sw_plugins PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sw_plugins PUBLIC sw::util PRIVATE ${CMAKE_DL_LIBS})
# What the built-in autocorrect goes by, where it isn't in the program's own ../share (a build tree).
get_filename_component(SW_AUTOCORRECT_DATA "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/autocorrect/data" ABSOLUTE)
set(STILLWATER_AUTOCORRECT_DATA "${SW_AUTOCORRECT_DATA}" CACHE PATH "The built-in autocorrect's words, fixes, keyboard and rules")
set_source_files_properties(plugins/lang_config.cpp PROPERTIES COMPILE_DEFINITIONS "STILLWATER_AUTOCORRECT_DATA=\"${STILLWATER_AUTOCORRECT_DATA}\"")

# What fetches a package's downloads (plugins/fetch.hpp), for Settings: the only part here that needs a network library.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SW_FETCH_CURL REQUIRED IMPORTED_TARGET libcurl)
add_library(sw_plugin_fetch STATIC plugins/fetch.cpp)
add_library(sw::plugin_fetch ALIAS sw_plugin_fetch)
sw_apply_lib_defaults(sw_plugin_fetch)
target_link_libraries(sw_plugin_fetch PUBLIC sw::plugins PRIVATE sw::net PkgConfig::SW_FETCH_CURL)

# stillwater-pkg: pack, inspect and install package images (plugins/image.hpp).
add_executable(stillwater-pkg tools/stillwater-pkg.cpp)
target_link_libraries(stillwater-pkg PRIVATE sw::plugins sw::theme)  # sw::theme: a package's styles are checked as it is packed

if(BUILD_TESTING)
    add_executable(plugin_package_test tests/package_test.cpp)
    target_link_libraries(plugin_package_test PRIVATE sw::plugins sw::plugin_fetch)
    add_test(NAME plugin_package COMMAND plugin_package_test)
    add_executable(personal_words_test tests/personal_words_test.cpp)
    target_link_libraries(personal_words_test PRIVATE sw::plugins)
    add_test(NAME personal_words COMMAND personal_words_test)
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

    # A package's icon and square picture (plugins/preview.hpp), for whoever lists packages: no plugin runtime in it.
    add_library(sw_plugin_preview STATIC plugins/preview.cpp)
    add_library(sw::plugin_preview ALIAS sw_plugin_preview)
    sw_apply_lib_defaults(sw_plugin_preview)
    target_link_libraries(sw_plugin_preview PUBLIC sw::plugins sw::ui_kit)
endif()
