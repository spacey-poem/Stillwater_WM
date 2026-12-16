# The encrypted vault: its format (format.*, cbor.*, crypto.*: libcrypto and libargon2 opened at run
# time), and myshell-vault, the daemon that serves an unlocked vault as a FUSE folder (main.cpp; Files'
# Vault plugin runs it) with its tray icon (tray.*, sd-bus).
cmake_minimum_required(VERSION 3.20)
project(stillwater-vault LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
# OpenSSL's headers only, for its types: libcrypto itself is dlopen()ed (crypto.cpp).
find_path(VAULT_OPENSSL_INCLUDE openssl/evp.h)

add_library(sw_vault_format STATIC format.cpp cbor.cpp crypto.cpp)
target_include_directories(sw_vault_format PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(VAULT_OPENSSL_INCLUDE)
    target_include_directories(sw_vault_format PRIVATE ${VAULT_OPENSSL_INCLUDE})
endif()
set_target_properties(sw_vault_format PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(sw_vault_format PRIVATE -Wall -Wextra)
target_link_libraries(sw_vault_format PUBLIC ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS})

pkg_check_modules(FUSE3 IMPORTED_TARGET fuse3)
pkg_check_modules(VAULT_SYSTEMD IMPORTED_TARGET libsystemd)
if(FUSE3_FOUND AND VAULT_SYSTEMD_FOUND)
    add_executable(myshell-vault main.cpp tray.cpp thumbnailer.cpp)
    target_compile_options(myshell-vault PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    target_link_libraries(myshell-vault PRIVATE sw_vault_format PkgConfig::FUSE3 PkgConfig::VAULT_SYSTEMD Threads::Threads)
    # Beside stillwater-files-neo, where Files looks first
    set_target_properties(myshell-vault PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tools/files-neo)
else()
    message(STATUS "myshell-vault: needs fuse3 and libsystemd (libfuse3-dev / fuse3-devel, libsystemd-dev): no vaults in Files")
endif()

if(BUILD_TESTING)
    add_executable(vault_format_test tests/vault_format_test.cpp)
    target_link_libraries(vault_format_test PRIVATE sw_vault_format)
    add_test(NAME vault-format COMMAND vault_format_test)
    if(TARGET myshell-vault)
        # Against the bar's own watcher and menu client, on a private bus (dbus-run-session)
        set(VAULT_SERVICES ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/services)
        add_executable(vault_tray_test tests/vault_tray_test.cpp tray.cpp
                       ${VAULT_SERVICES}/services/sni_watcher.cpp ${VAULT_SERVICES}/services/dbusmenu.cpp
                       ${VAULT_SERVICES}/services/sdbus.cpp)
        target_link_libraries(vault_tray_test PRIVATE PkgConfig::VAULT_SYSTEMD Threads::Threads)
        target_include_directories(vault_tray_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${VAULT_SERVICES})
        find_program(VAULT_DBUS_RUN_SESSION dbus-run-session)
        if(VAULT_DBUS_RUN_SESSION)
            add_test(NAME vault-tray COMMAND ${VAULT_DBUS_RUN_SESSION} -- $<TARGET_FILE:vault_tray_test>)
        endif()
    endif()
endif()
