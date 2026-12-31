cmake_minimum_required(VERSION 3.20)
project(stillwater-cpp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

include(CTest)
include(cmake/DevOverrides.cmake)

add_subdirectory(libs)
add_subdirectory(plugin/stillwater)
add_subdirectory(plugin/split)  # the interface in a process of its own (off unless the session asks: docs/split-plan.md)
add_subdirectory(tools/settingsd)
add_subdirectory(tools/overlay)
add_subdirectory(tools/cast-picker)  # xdg-desktop-portal-wlr's chooser: the share picker
add_subdirectory(tools/web-agent)  # the browsing agent's program and its sandboxed browser (docs/web-agent.md)
add_subdirectory(tools/remote-desktop)  # the RemoteDesktop portal's backend
add_subdirectory(tools/account-agent)
add_subdirectory(tools/spatial)  # stillwater-spatial: what a window plays, heard from its side of the screen
add_subdirectory(tools/speech)  # stillwater-reader, stillwater-dictate: reading out and dictation (docs/speech.md)
add_subdirectory(tools/lock)
add_subdirectory(tools/face-presence)  # one face look before the dim: someone there keeps the session awake
add_subdirectory(tools/autocorrect)  # myshell-autocorrect: the input-method daemon (C)
add_subdirectory(tools/chrome-tabs)  # the browser extension's native messaging host
add_subdirectory(tools/vault)  # myshell-vault: encrypted vaults (Files' Vault) as FUSE folders, its tray icon
if(TARGET sw::ui_kit)
    add_subdirectory(tools/settings)
    add_subdirectory(tools/archive)  # myshell-archive (archives as FUSE folders) and the 7-Zip reader Files uses
    add_subdirectory(tools/thumbnailer)  # myshell-thumbnailer: posters, storyboards, ThumbHash (Files, vaults)
    add_subdirectory(tools/files-neo)
    if(TARGET sw::plugin_draw)
        add_subdirectory(tools/app-host)  # stillwater-app: plugin apps in their own process
    endif()
    add_subdirectory(tools/wallpaper-viewer)
    add_subdirectory(tools/style)  # stillwater-style: check, draw and choose how the controls look (docs/styles.md)
endif()
