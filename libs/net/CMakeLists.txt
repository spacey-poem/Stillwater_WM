# Internet through the broker (system/net, docs/network.md): what our own parts and the plugins' hosts put on a curl handle.
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(SW_NET_CURL REQUIRED IMPORTED_TARGET libcurl)
add_library(sw_net STATIC net/client.cpp net/proxy.cpp net/mdns.cpp)
add_library(sw::net ALIAS sw_net)
sw_apply_lib_defaults(sw_net)
target_include_directories(sw_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(sw_net PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../util)  # util/json.hpp, a header
target_link_libraries(sw_net PUBLIC PkgConfig::SW_NET_CURL Threads::Threads)

if(BUILD_TESTING)
    add_executable(net_client_test tests/client_test.cpp)
    target_link_libraries(net_client_test PRIVATE sw::net)
    set_target_properties(net_client_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME net_client COMMAND net_client_test)
endif()
