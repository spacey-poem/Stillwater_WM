# Environment variables that add places to load code or packages from, for the probes and for
# developing plugins: STILLWATER_WASM_LIB, STILLWATER_SYSTEM_PLUGINS, STILLWATER_PREINSTALLED_PLUGINS (packages there are enabled
# with their permissions granted), STILLWATER_SETTINGS_PLUGINS.
# Off, the code that reads them isn't compiled in. install.sh always builds with it off.
option(MYSHELL_DEV_OVERRIDES "Developer builds: let environment variables add plugin load paths" OFF)
if(MYSHELL_DEV_OVERRIDES)
    add_compile_definitions(MYSHELL_DEV_OVERRIDES=1)
    message(STATUS "stillwater developer build: environment variables may add plugin load paths (not for installing)")
endif()
