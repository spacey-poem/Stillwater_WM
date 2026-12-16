# stillwater-chrome-tabs-bridge: the Browser Tab Sync extension's native messaging host
# (Chrome stdio <-> myshell-browser-tabs.sock). No dependencies.
add_executable(stillwater-chrome-tabs-bridge bridge.cpp)
target_compile_options(stillwater-chrome-tabs-bridge PRIVATE -Wall -Wextra)
install(TARGETS stillwater-chrome-tabs-bridge RUNTIME DESTINATION lib/stillwater-core/bin)
