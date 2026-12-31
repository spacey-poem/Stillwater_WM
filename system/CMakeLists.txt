# The machine's root services: the user-switch helper (phase 7's sign-in, sessions, power)
# and the eBPF network monitor. Built to build/system; installed by system/install.sh.
#   cmake -S system -B build/system && cmake --build build/system
cmake_minimum_required(VERSION 3.20)
project(myshell-system CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
find_package(PkgConfig REQUIRED)
# Where system/install.sh puts the programs these daemons start (its PREFIX).
set(STILLWATER_PREFIX "/usr/local" CACHE STRING "The install prefix (system/install.sh passes its PREFIX)")

add_executable(myshell-userswitchd userswitch/userswitchd.cpp userswitch/pin_store.cpp userswitch/devices.cpp)
# libcrypt (the PINs' hashes): the header only, it's opened at run time (.so.2 or .so.1).
target_link_libraries(myshell-userswitchd PRIVATE pam ${CMAKE_DL_LIBS})
target_compile_definitions(myshell-userswitchd PRIVATE STILLWATER_BINDIR="${STILLWATER_PREFIX}/bin" STILLWATER_DATADIR="${STILLWATER_PREFIX}/share/stillwater-core")

# Network counters and fanotify writer pids (netmon/fswatch.h). The checked-in netmon.skel.h
# embeds the BPF object, so only libbpf is needed.
pkg_check_modules(LIBBPF IMPORTED_TARGET libbpf)
if(LIBBPF_FOUND)
    add_executable(stillwater-netmon netmon/netmon_daemon.cpp netmon/fswatch.cpp)
    target_link_libraries(stillwater-netmon PRIVATE PkgConfig::LIBBPF)
else()
    message(WARNING "libbpf not found: stillwater-netmon is not built")
endif()

# The plugin compiler (wasm-compiler/): the runtime library is opened at run time.
add_executable(stillwater-wasm-compiler wasm-compiler/compiler.cpp)
target_include_directories(stillwater-wasm-compiler PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../crates/plugin-runtime/include)
target_compile_definitions(stillwater-wasm-compiler PRIVATE
    STILLWATER_WASM_LIBRARY="${STILLWATER_PREFIX}/lib/stillwater/libstillwater_wasm.so")
target_link_libraries(stillwater-wasm-compiler PRIVATE ${CMAKE_DL_LIBS})

# The apps' encrypted storage (docs/storage.md): the root daemon, its PAM module, the key store's test.
# libcrypto (AES-GCM, HMAC) and libargon2 (Argon2id) are both opened at run time: distributions ship
# OpenSSL 3 or 4 under different sonames (keystore.cpp). Only OpenSSL's headers are needed here.
find_package(OpenSSL 3.0 COMPONENTS Crypto)
if(OPENSSL_FOUND)
    add_library(swstorage_keystore STATIC storage/keystore.cpp)
    target_include_directories(swstorage_keystore PRIVATE ${OPENSSL_INCLUDE_DIR})
    target_link_libraries(swstorage_keystore PUBLIC ${CMAKE_DL_LIBS})
    set_target_properties(swstorage_keystore PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_executable(stillwater-storaged storage/storaged.cpp)
    target_link_libraries(stillwater-storaged PRIVATE swstorage_keystore)
    target_compile_definitions(stillwater-storaged PRIVATE STILLWATER_BINDIR="${STILLWATER_PREFIX}/bin")
    # The setgid door to it (storage_pass.cpp): no library but libc's and libgcc_s (libstdc++ static).
    # Not -static-libgcc: the EL9 toolset's static unwinder needs glibc 2.35 (_dl_find_object).
    add_executable(stillwater-storage-pass storage/storage_pass.cpp)
    target_link_options(stillwater-storage-pass PRIVATE -static-libstdc++)
    set(SW_STORAGED_SOCKET "/run/stillwater-storaged.sock" CACHE STRING "Where stillwater-storage-pass finds the daemon")
    target_compile_definitions(stillwater-storage-pass PRIVATE STILLWATER_BINDIR="${STILLWATER_PREFIX}/bin"
        STILLWATER_STORAGED_SOCKET_PATH="${SW_STORAGED_SOCKET}")
    add_library(pam_stillwater_storage MODULE storage/pam_stillwater_storage.cpp)
    target_link_libraries(pam_stillwater_storage PRIVATE pam)
    set_target_properties(pam_stillwater_storage PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden)
    # The terminal tool (and the test's client): the client library apps use, from libs/plugins.
    add_executable(stillwater-storage storage/storage_cli.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../libs/plugins/plugins/storage_client.cpp)
    target_include_directories(stillwater-storage PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../libs/plugins)
    add_executable(storage_keystore_test storage/keystore.cpp storage/keystore_test.cpp)
    target_include_directories(storage_keystore_test PRIVATE ${OPENSSL_INCLUDE_DIR})
    target_link_libraries(storage_keystore_test PRIVATE ${CMAKE_DL_LIBS})
else()
    message(WARNING "OpenSSL 3 not found: stillwater-storaged is not built")
endif()

# The network broker and the dialer (net/; docs/network.md). The rules for plugins' hosts are the hosts' own file.
find_package(Threads REQUIRED)
add_executable(stillwater-netd net/netd.cpp net/policy.cpp net/ways.cpp net/usage.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../libs/net/net/mdns.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../libs/plugins/plugins/net_rule.cpp)
target_include_directories(stillwater-netd PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../libs/net ${CMAKE_CURRENT_SOURCE_DIR}/../libs/plugins
    ${CMAKE_CURRENT_SOURCE_DIR}/../libs/util)
target_compile_options(stillwater-netd PRIVATE -Wall -Wextra)
# (sd-bus: whether NetworkManager calls the connection metered.)
pkg_check_modules(SW_NETD_SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
target_link_libraries(stillwater-netd PRIVATE Threads::Threads PkgConfig::SW_NETD_SYSTEMD)
add_executable(stillwater-net-dialer net/dialer.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../libs/net/net/mdns.cpp)
target_include_directories(stillwater-net-dialer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../libs/net ${CMAKE_CURRENT_SOURCE_DIR}/../libs/util)
target_compile_options(stillwater-net-dialer PRIVATE -Wall -Wextra)
target_link_libraries(stillwater-net-dialer PRIVATE Threads::Threads)
