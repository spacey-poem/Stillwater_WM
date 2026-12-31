add_library(sw_services STATIC
    services/accelerometer.cpp
    services/app_menu.cpp
    services/app_menu_config.cpp
    services/app_menu_gen.cpp
    services/app_menu_keys.cpp
    services/app_menu_runner.cpp
    services/app_menu_scanner.cpp
    services/app_menu_snapshot.cpp
    services/internal_menu.cpp
    services/internal_menu_client.cpp
    services/app_automation.cpp
    services/browser_tabs.cpp
    services/calculator.cpp
    services/clipboard_history.cpp
    services/color_scheme.cpp
    services/desktop_files.cpp
    services/disk_cleanup.cpp
    services/launcher.cpp
    services/palette_controller.cpp
    services/palette_model.cpp
    services/palette_native.cpp
    services/scratch_store.cpp
    services/settingsd_client.cpp
    services/tray_store.cpp
)
add_library(sw::services ALIAS sw_services)
sw_apply_lib_defaults(sw_services)

target_include_directories(sw_services PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sw_services PUBLIC sw::util sw::video)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(SDBUS QUIET IMPORTED_TARGET libsystemd)
endif()

if(SDBUS_FOUND)
    message(STATUS "stillwater services: sd-bus from libsystemd ${SDBUS_VERSION}")
    target_sources(sw_services PRIVATE
        services/apps.cpp
        services/art_cache.cpp
        services/atspi_reader.cpp
        services/atspi_rules.cpp
        services/calendar.cpp
        services/dbusmenu.cpp
        services/files.cpp
        services/mpris.cpp
        services/notify_daemon.cpp
        services/notify_store.cpp
        services/player_bus.cpp
        services/polkit_agent.cpp
        services/privacy_scan.cpp
        services/sdbus.cpp
        services/shell_bus.cpp
        services/sni_watcher.cpp
        services/storyboard.cpp
        services/sys_bluetooth.cpp
        services/sys_location.cpp
        services/sys_network.cpp
        services/sys_power.cpp
        services/ui_service.cpp
    )
    target_link_libraries(sw_services PUBLIC PkgConfig::SDBUS)
    target_compile_definitions(sw_services PUBLIC MYSHELL_HAVE_SDBUS)

    pkg_check_modules(PULSE QUIET IMPORTED_TARGET libpulse)
    if(PULSE_FOUND)
        message(STATUS "stillwater services: libpulse ${PULSE_VERSION}")
        target_sources(sw_services PRIVATE services/audio_pulse.cpp)
        target_link_libraries(sw_services PUBLIC PkgConfig::PULSE)
        target_compile_definitions(sw_services PUBLIC MYSHELL_HAVE_PULSE)
    endif()

    pkg_check_modules(CURL QUIET IMPORTED_TARGET libcurl)
    if(CURL_FOUND)
        target_link_libraries(sw_services PUBLIC PkgConfig::CURL sw::net)
        target_compile_definitions(sw_services PUBLIC MYSHELL_HAVE_CURL)
    endif()
endif()

if(BUILD_TESTING OR MYSHELL_TESTS)
    add_executable(palette_model_test
        tests/palette_model_test.cpp
        services/palette_model.cpp
        services/palette_controller.cpp
        services/calculator.cpp
    )
    target_include_directories(palette_model_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(palette_model_test PRIVATE sw::util)
    target_compile_options(palette_model_test PRIVATE -Wall -Wextra)
    set_target_properties(palette_model_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME palette_model COMMAND palette_model_test)

    add_executable(app_automation_test
        tests/app_automation_test.cpp
        services/app_automation.cpp
        services/browser_tabs.cpp
        services/palette_native.cpp
    )
    target_include_directories(app_automation_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(app_automation_test PRIVATE sw::util)
    target_compile_options(app_automation_test PRIVATE -Wall -Wextra)
    set_target_properties(app_automation_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME app_automation COMMAND app_automation_test)

    add_executable(atspi_rules_test
        tests/atspi_rules_test.cpp
        services/atspi_rules.cpp
    )
    target_include_directories(atspi_rules_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(atspi_rules_test PRIVATE -Wall -Wextra)
    set_target_properties(atspi_rules_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME atspi_rules COMMAND atspi_rules_test)

    add_executable(app_menu_test
        tests/app_menu_test.cpp
        services/app_menu.cpp
        services/app_menu_config.cpp
        services/app_menu_gen.cpp
        services/app_menu_keys.cpp
        services/app_menu_runner.cpp
        services/app_menu_scanner.cpp
        services/app_menu_snapshot.cpp
        services/internal_menu.cpp
        services/atspi_rules.cpp
    )
    target_include_directories(app_menu_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(app_menu_test PRIVATE sw::util pthread)
    target_compile_options(app_menu_test PRIVATE -Wall -Wextra)
    set_target_properties(app_menu_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME app_menu COMMAND app_menu_test)

    add_executable(notify_store_test
        tests/notify_store_test.cpp
        services/notify_store.cpp
    )
    target_include_directories(notify_store_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(notify_store_test PRIVATE sw::util)
    set_target_properties(notify_store_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME notify_store COMMAND notify_store_test)

    add_executable(clipboard_history_test
        tests/clipboard_history_test.cpp
        services/clipboard_history.cpp
    )
    target_include_directories(clipboard_history_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(clipboard_history_test PRIVATE sw::util)
    target_compile_options(clipboard_history_test PRIVATE -Wall -Wextra)
    set_target_properties(clipboard_history_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME clipboard_history COMMAND clipboard_history_test)

    add_executable(tray_store_test
        tests/tray_store_test.cpp
        services/tray_store.cpp
    )
    target_include_directories(tray_store_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    set_target_properties(tray_store_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME tray_store COMMAND tray_store_test)

    add_executable(accelerometer_test tests/accelerometer_test.cpp services/accelerometer.cpp)
    target_include_directories(accelerometer_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(accelerometer_test PRIVATE pthread)
    if(SDBUS_FOUND)
        target_link_libraries(accelerometer_test PRIVATE PkgConfig::SDBUS)
        target_compile_definitions(accelerometer_test PRIVATE MYSHELL_HAVE_SDBUS)
    endif()
    set_target_properties(accelerometer_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME accelerometer COMMAND accelerometer_test)

    if(SDBUS_FOUND)
        add_executable(polkit_agent_test
            tests/polkit_agent_test.cpp
            services/polkit_agent.cpp
            services/sdbus.cpp
        )
        target_include_directories(polkit_agent_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_link_libraries(polkit_agent_test PRIVATE PkgConfig::SDBUS pthread)
        set_target_properties(polkit_agent_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME polkit_agent COMMAND polkit_agent_test)

        add_executable(sni_watcher_test
            tests/sni_watcher_test.cpp
            services/sni_watcher.cpp
            services/sdbus.cpp
        )
        target_include_directories(sni_watcher_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_link_libraries(sni_watcher_test PRIVATE PkgConfig::SDBUS pthread)
        set_target_properties(sni_watcher_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME sni_watcher COMMAND sni_watcher_test)
    endif()
endif()
