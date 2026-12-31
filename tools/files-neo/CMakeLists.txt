cmake_minimum_required(VERSION 3.20)
project(stillwater-files-neo LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET wayland-client wayland-egl egl glesv2 xkbcommon libsystemd zlib libcurl)
# Flatpak bundles are GVariants (packages.cpp)
pkg_check_modules(GLIB_DEPS REQUIRED IMPORTED_TARGET glib-2.0)

set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Shared Skia install")
find_package(Skia REQUIRED CONFIG PATHS ${MYSHELL_SKIA_DIR})
set(MYSHELL_SKIA_RPATH "${Skia_LIBRARY_DIR}" CACHE PATH "Skia runtime library directory")

pkg_get_variable(WL_PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${GEN})
set(PROTO_SOURCES)
foreach(xml
    ${WL_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml
    ${WL_PROTOCOLS}/stable/viewporter/viewporter.xml
    ${WL_PROTOCOLS}/staging/fractional-scale/fractional-scale-v1.xml
    ${WL_PROTOCOLS}/staging/cursor-shape/cursor-shape-v1.xml
    ${WL_PROTOCOLS}/stable/tablet/tablet-v2.xml
    ${WL_PROTOCOLS}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
    ${WL_PROTOCOLS}/unstable/text-input/text-input-unstable-v3.xml
    ${WL_PROTOCOLS}/unstable/pointer-gestures/pointer-gestures-unstable-v1.xml
    ${WL_PROTOCOLS}/unstable/idle-inhibit/idle-inhibit-unstable-v1.xml
    ${WL_PROTOCOLS}/unstable/xdg-foreign/xdg-foreign-unstable-v2.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/../../protocols/ext-background-effect-v1.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/../../protocols/stillwater-touch-v1.xml)
    get_filename_component(base ${xml} NAME_WE)
    add_custom_command(OUTPUT ${GEN}/${base}-client-protocol.h ${GEN}/${base}-protocol.c
        COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${GEN}/${base}-client-protocol.h
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${GEN}/${base}-protocol.c
        DEPENDS ${xml})
    list(APPEND PROTO_SOURCES ${GEN}/${base}-client-protocol.h ${GEN}/${base}-protocol.c)
endforeach()

if(NOT TARGET sw_sevenzip)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../archive ${CMAKE_CURRENT_BINARY_DIR}/archive)
endif()
if(NOT TARGET sw_util)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
endif()

add_executable(stillwater-files-neo
    main.cpp
    spawn.cpp
    wm_room.cpp
    wm_menu.cpp
    file_ops.cpp
    transfers.cpp
    udisks.cpp
    prefs.cpp
    file_mime.cpp
    details.cpp
    stall_reporter.cpp
    archives.cpp
    app_installer.cpp
    sw_packages.cpp
    app_storage.cpp
    packages.cpp
    programs.cpp
    windows_apps.cpp
    folder_style.cpp
    picker.cpp
    service.cpp
    access.cpp
    keyboard_focus.cpp
    app.cpp
    sections.cpp
    page.cpp
    folder_page.cpp
    page_terminal.cpp
    page_perms.cpp
    folder_survey.cpp
    folder_project.cpp
    folder_wine.cpp
    doc_info.cpp
    media_info.cpp
    media_page.cpp
    audio_page.cpp
    archive_info.cpp
    archive_page.cpp
    package_page.cpp
    win_info.cpp
    win_page.cpp
    doc_page.cpp
    stacks.cpp
    stacks_ui.cpp
    fs_model.cpp
    nav_tree.cpp
    sd_detect.cpp
    desktop_apps.cpp
    tracker_index.cpp
    wl/display.cpp
    wl/egl.cpp
    wl/input.cpp
    wl/dnd.cpp
    ${PROTO_SOURCES}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/ui/ui/thumbnail.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/services/services/internal_menu.cpp
    media_viewer.cpp
    digest.cpp
    mpris_service.cpp
    plugins/register.cpp
    plugins/wasm_plugin.cpp
    plugins/archive_wasm_plugin.cpp
    plugins/cloud_mounts.cpp
    plugins/oauth_listener.cpp
    ../app-host/net.cpp
    ../../plugin/stillwater/ext/swr_dl.cpp)

option(FILES_PLUGIN_VAULT  "Build with Vault integration"        ON)

# Archives (archives.cpp) need libsecret (passwords in the keyring), whatever plugins are built.
# Hashes, PBKDF2 and random bytes (digest.cpp) come from GLib, which libsecret brings: no OpenSSL.
# OCR runs the tesseract program (media_viewer.cpp): optional at run time, nothing to link.
pkg_check_modules(SECRET_DEPS REQUIRED IMPORTED_TARGET libsecret-1)
target_link_libraries(stillwater-files-neo PRIVATE PkgConfig::SECRET_DEPS)

if(FILES_PLUGIN_VAULT)
    pkg_check_modules(VAULT_DEPS REQUIRED IMPORTED_TARGET libsecret-1)
    target_link_libraries(stillwater-files-neo PRIVATE PkgConfig::VAULT_DEPS)
    target_sources(stillwater-files-neo PRIVATE plugins/vault_plugin.cpp)
    target_compile_definitions(stillwater-files-neo PRIVATE FILES_HAVE_VAULT)
endif()

target_include_directories(stillwater-files-neo PRIVATE
    ${GEN}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../app-host
    ${CMAKE_CURRENT_SOURCE_DIR}/../../crates/plugin-runtime/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/services
    ${CMAKE_CURRENT_SOURCE_DIR}/../../plugin/stillwater)

execute_process(
    COMMAND git -C "${CMAKE_CURRENT_SOURCE_DIR}" describe --tags --always --dirty
    OUTPUT_VARIABLE FILES_NEO_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT FILES_NEO_VERSION)
    set(FILES_NEO_VERSION "dev")
endif()
# In a source file, not a definition: a changed definition compiles every file of the target again,
# at each commit. configure_file leaves the file alone when the version is the same.
configure_file(version.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/version.cpp @ONLY)
target_sources(stillwater-files-neo PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/version.cpp)

target_compile_definitions(stillwater-files-neo PRIVATE
    MYSHELL_HAVE_MPV
    MYSHELL_WASM_LIB="${MYSHELL_WASM_LIB}")
target_compile_options(stillwater-files-neo PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-unused-parameter;-Wno-missing-field-initializers;-fno-rtti>)
target_link_libraries(stillwater-files-neo PRIVATE
    sw::net
    sw::plugin_draw
    sw::plugins
    sw::ui_a11y
    sw::ui_kit
    sw::ui_terminal
    sw::video
    sw::util
    sw_sevenzip
    PkgConfig::DEPS
    PkgConfig::GLIB_DEPS
    ${CMAKE_DL_LIBS}
    Threads::Threads)

set_target_properties(stillwater-files-neo PROPERTIES
    ENABLE_EXPORTS ON
    BUILD_WITH_INSTALL_RPATH ON
    INSTALL_RPATH "${MYSHELL_SKIA_RPATH}")

if(BUILD_TESTING)
    # digest.cpp against the published vectors (FIPS 180, RFC 7914's PBKDF2-HMAC-SHA256).
    add_executable(digest_test tests/digest_test.cpp digest.cpp)
    target_include_directories(digest_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(digest_test PRIVATE PkgConfig::SECRET_DEPS)
    add_test(NAME files-digest COMMAND digest_test)

    # what a Files plugin may name, read and sign in with: hostile ids, paths, tokens and clients
    add_executable(cloud_mounts_test tests/cloud_mounts_test.cpp plugins/cloud_mounts.cpp plugins/oauth_listener.cpp)
    target_include_directories(cloud_mounts_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(cloud_mounts_test PRIVATE sw::util Threads::Threads)
    add_test(NAME files-cloud-mounts COMMAND cloud_mounts_test)

    # windows_apps.cpp on a made-up home: Windows programs, installers, prefixes, runners, a run
    add_executable(windows_apps_test tests/windows_apps_test.cpp windows_apps.cpp spawn.cpp)
    target_include_directories(windows_apps_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME files-windows-apps COMMAND windows_apps_test)

    # folder_survey.cpp on a made-up downloads folder: kinds, largest, recent, every clean-up group
    add_executable(folder_survey_test tests/folder_survey_test.cpp folder_survey.cpp file_ops.cpp)
    target_include_directories(folder_survey_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME files-folder-survey COMMAND folder_survey_test)

    # folder_project.cpp: build files' commands, a real git repository, one whose config would start a program
    add_executable(folder_project_test tests/folder_project_test.cpp folder_project.cpp spawn.cpp)
    target_include_directories(folder_project_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME files-folder-project COMMAND folder_project_test)

    # folder_wine.cpp on made-up prefixes: version, bitness, runner, shortcuts' programs, Program Files, tools' lines
    add_executable(folder_wine_test tests/folder_wine_test.cpp folder_wine.cpp windows_apps.cpp spawn.cpp)
    target_include_directories(folder_wine_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME files-folder-wine COMMAND folder_wine_test)

    # doc_info.cpp on made-up documents: Office zips, Markdown front matter written (date, tags, undo kept), tags, names, a PDF
    add_executable(doc_info_test tests/doc_info_test.cpp doc_info.cpp media_info.cpp archive_info.cpp folder_survey.cpp file_ops.cpp spawn.cpp)
    target_include_directories(doc_info_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(doc_info_test PRIVATE PkgConfig::DEPS sw_sevenzip)
    add_test(NAME files-doc-info COMMAND doc_info_test)

    # media_info.cpp: picture headers and EXIF on made-up bytes, ffprobe's output, subtitle files, where a video was left
    add_executable(media_info_test tests/media_info_test.cpp media_info.cpp folder_survey.cpp file_ops.cpp spawn.cpp)
    target_include_directories(media_info_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME files-media-info COMMAND media_info_test)

    # archive_info.cpp on made-up archives: extracted already, a tarball and its checksum, passwords, a name that climbs
    # out, split parts, a comic book, peeks, a damaged zip tested
    add_executable(archive_info_test tests/archive_info_test.cpp archive_info.cpp folder_survey.cpp file_ops.cpp spawn.cpp)
    target_include_directories(archive_info_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(archive_info_test PRIVATE sw_sevenzip)
    add_test(NAME files-archive-info COMMAND archive_info_test)

    # packages.cpp: rpm's outputs (canned), .deb files made here (read by Files' own ar + tar), Flatpak references,
    # repositories and a bundle (a GVariant made here), the commands for each system
    add_executable(packages_test tests/packages_test.cpp packages.cpp archive_info.cpp folder_survey.cpp file_ops.cpp spawn.cpp)
    target_include_directories(packages_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(packages_test PRIVATE sw_sevenzip PkgConfig::GLIB_DEPS PkgConfig::DEPS)
    add_test(NAME files-packages COMMAND packages_test)

    # win_info.cpp: Wine's own programs, a signed one, an .msi made here (its summary in the mini stream), Wine's log lines
    add_executable(win_info_test tests/win_info_test.cpp win_info.cpp windows_apps.cpp spawn.cpp)
    target_include_directories(win_info_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME files-win-info COMMAND win_info_test)

    # stacks.cpp on a made-up home: the original app's stacks.json, names, adding, removing, undo, two windows
    add_executable(stacks_test tests/stacks_test.cpp stacks.cpp)
    target_include_directories(stacks_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util)
    target_link_libraries(stacks_test PRIVATE Threads::Threads)
    add_test(NAME files-stacks COMMAND stacks_test)

    # sd_detect.cpp: direct mmcblk/mspblk, udev media/model tags, sysfs device/USB reader strings, and negative USB/SSD cases
    add_executable(sd_detect_test tests/sd_detect_test.cpp sd_detect.cpp)
    target_include_directories(sd_detect_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME files-sd-detect COMMAND sd_detect_test)
endif()
