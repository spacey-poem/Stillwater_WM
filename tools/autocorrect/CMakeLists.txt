cmake_minimum_required(VERSION 3.16)
project(myshell-autocorrect LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client xkbcommon)
# The suggestion popout (popout.c) draws itself.
pkg_check_modules(PANGOCAIRO REQUIRED pangocairo)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

# zwp_input_method_manager_v2 is a wlroots-originated protocol extension, not
# part of the wayland-protocols package this distro ships — vendored in
# protocols/ alongside this repo's other non-upstream protocol XMLs (see
# that file's header for provenance).
set(PROTO_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/proto_gen)
file(MAKE_DIRECTORY ${PROTO_GEN_DIR})

set(IM_XML ${CMAKE_CURRENT_SOURCE_DIR}/../../protocols/input-method-unstable-v2.xml)
set(IM_HEADER ${PROTO_GEN_DIR}/input-method-unstable-v2-client-protocol.h)
set(IM_SOURCE ${PROTO_GEN_DIR}/input-method-unstable-v2-protocol.c)

add_custom_command(
    OUTPUT ${IM_HEADER}
    COMMAND ${WAYLAND_SCANNER} client-header ${IM_XML} ${IM_HEADER}
    DEPENDS ${IM_XML}
)
add_custom_command(
    OUTPUT ${IM_SOURCE}
    COMMAND ${WAYLAND_SCANNER} private-code ${IM_XML} ${IM_SOURCE}
    DEPENDS ${IM_XML}
)

# Client code for the protocols the popout uses: its own Alt+digit picks
# (protocols/myshell-autocorrect-v1.xml), crisp fractional scaling, and
# a hand cursor over its chips (cursor-shape refers to tablet-v2 types).
set(POPOUT_PROTO_SOURCES "")
function(generate_client_protocol name xml)
    set(header ${PROTO_GEN_DIR}/${name}-client-protocol.h)
    set(source ${PROTO_GEN_DIR}/${name}-protocol.c)
    add_custom_command(OUTPUT ${header} COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${header} DEPENDS ${xml})
    add_custom_command(OUTPUT ${source} COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${source} DEPENDS ${xml})
    set(POPOUT_PROTO_SOURCES ${POPOUT_PROTO_SOURCES} ${header} ${source} PARENT_SCOPE)
endfunction()
generate_client_protocol(myshell-autocorrect-v1 ${CMAKE_CURRENT_SOURCE_DIR}/../../protocols/myshell-autocorrect-v1.xml)
generate_client_protocol(virtual-keyboard-unstable-v1 ${CMAKE_CURRENT_SOURCE_DIR}/../../protocols/virtual-keyboard-unstable-v1.xml)
generate_client_protocol(fractional-scale-v1 ${WAYLAND_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml)
generate_client_protocol(viewporter ${WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml)
generate_client_protocol(cursor-shape-v1 ${WAYLAND_PROTOCOLS_DIR}/staging/cursor-shape/cursor-shape-v1.xml)
generate_client_protocol(tablet-v2 ${WAYLAND_PROTOCOLS_DIR}/stable/tablet/tablet-v2.xml)

if(NOT TARGET sw_plugins)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
endif()

get_filename_component(MYSHELL_WASM_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../target/release/libstillwater_wasm.so" ABSOLUTE)
set(MYSHELL_WASM_LIB "${MYSHELL_WASM_SRC}" CACHE FILEPATH "Where autocorrect opens the plugin runtime first")

add_executable(myshell-autocorrect
    main.c
    im_bridge.cpp
    personal.cpp
    popout.c
    dict.c
    corrector.c
    fixes.c
    rules.cpp
    learn.c
    decide.c
    pairs.c
    emoji.c
    typed.c
    ${IM_SOURCE}
    ${IM_HEADER}
    ${POPOUT_PROTO_SOURCES}
)

target_include_directories(myshell-autocorrect PRIVATE
    ${PROTO_GEN_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../crates/plugin-runtime/include
    ${WAYLAND_CLIENT_INCLUDE_DIRS}
    ${PANGOCAIRO_INCLUDE_DIRS}
)
target_link_libraries(myshell-autocorrect PRIVATE sw::plugins ${WAYLAND_CLIENT_LIBRARIES} ${PANGOCAIRO_LIBRARIES} m ${CMAKE_DL_LIBS})
target_compile_options(myshell-autocorrect PRIVATE ${WAYLAND_CLIENT_CFLAGS_OTHER} ${PANGOCAIRO_CFLAGS_OTHER})
target_compile_definitions(myshell-autocorrect PRIVATE MYSHELL_WASM_LIB="${MYSHELL_WASM_LIB}")

# What the built-in goes by, English (data/gen-freq.py and data/gen-fixes.py regenerate its words and fixes).
set(ENGLISH_DIR ${CMAKE_CURRENT_SOURCE_DIR}/data)
set(ENGINE dict.c corrector.c fixes.c rules.cpp)

# Offline accuracy/false-positive harness — see eval/ac-eval.c. Not built
# by default or installed:
#   eval/fetch-data.sh && cmake --build <dir> --target ac-eval && <dir>/ac-eval
add_executable(ac-eval EXCLUDE_FROM_ALL
    eval/ac-eval.c
    ${ENGINE}
)
target_compile_definitions(ac-eval PRIVATE
    EVAL_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/eval/data"
    EVAL_LEXICON_DIR="${ENGLISH_DIR}")
target_link_libraries(ac-eval PRIVATE sw::util m ${CMAKE_DL_LIBS})

# This engine's answers for a list of words, to compare with the one packs carry — see eval/engine-dump.c.
add_executable(engine-dump EXCLUDE_FROM_ALL eval/engine-dump.c ${ENGINE})
target_link_libraries(engine-dump PRIVATE sw::util m ${CMAKE_DL_LIBS})

# A pack's files broken at random — see eval/files-fuzz.c.
add_executable(files-fuzz EXCLUDE_FROM_ALL eval/files-fuzz.c ${ENGINE})
target_compile_definitions(files-fuzz PRIVATE EVAL_LEXICON_DIR="${ENGLISH_DIR}")
target_compile_options(files-fuzz PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all -g)
target_link_options(files-fuzz PRIVATE -fsanitize=address,undefined)
target_link_libraries(files-fuzz PRIVATE sw::util m ${CMAKE_DL_LIBS})

# learn.c's rules against a fake clock — see eval/learn-test.c. Not built
# by default:  cmake --build <dir> --target learn-test && <dir>/learn-test $(mktemp -d)
add_executable(learn-test EXCLUDE_FROM_ALL
    eval/learn-test.c
    learn.c
)

# Finding words and correcting them in any script, and typed.c (what counts
# as typing) — see eval/decide-test.c. Not built by default:
#   cmake --build <dir> --target decide-test && <dir>/decide-test
add_executable(decide-test EXCLUDE_FROM_ALL
    eval/decide-test.c
    decide.c
    ${ENGINE}
    typed.c
)
target_compile_definitions(decide-test PRIVATE EVAL_LEXICON_DIR="${ENGLISH_DIR}")
target_link_libraries(decide-test PRIVATE sw::util m ${CMAKE_DL_LIBS})

# pairs.c (auto-closed brackets and quotes) against scripted text states — see
# eval/pairs-test.c. Not built by default:
#   cmake --build <dir> --target pairs-test && <dir>/pairs-test
add_executable(pairs-test EXCLUDE_FROM_ALL
    eval/pairs-test.c
    pairs.c
)

# emoji.c (inline colon shortcodes) against scripted text states — see
# eval/emoji-test.c. Not built by default:
#   cmake --build <dir> --target emoji-test && <dir>/emoji-test
add_executable(emoji-test EXCLUDE_FROM_ALL
    eval/emoji-test.c
    emoji.c
)

# Sentence-level replay through the daemon's own decision code — see
# eval/sentence-eval.c. Not built by default:
#   cmake --build <dir> --target sentence-eval && <dir>/sentence-eval [--test]
add_executable(sentence-eval EXCLUDE_FROM_ALL
    eval/sentence-eval.c
    decide.c
    ${ENGINE}
)
target_compile_definitions(sentence-eval PRIVATE
    EVAL_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/eval/data"
    EVAL_LEXICON_DIR="${ENGLISH_DIR}")
target_link_libraries(sentence-eval PRIVATE sw::util m ${CMAKE_DL_LIBS})

# Renders sample popouts to a PNG (popout.c's drawing only) — see
# eval/popout-render-test.c. Not built by default.
add_executable(popout-render-test EXCLUDE_FROM_ALL eval/popout-render-test.c popout.c ${POPOUT_PROTO_SOURCES} ${IM_SOURCE} ${IM_HEADER})
target_include_directories(popout-render-test PRIVATE ${PROTO_GEN_DIR} ${WAYLAND_CLIENT_INCLUDE_DIRS} ${PANGOCAIRO_INCLUDE_DIRS})
target_link_libraries(popout-render-test PRIVATE ${WAYLAND_CLIENT_LIBRARIES} ${PANGOCAIRO_LIBRARIES} m)

# WASM IME bridge + custom UTF-8 dictionary/keyboard test harness — see
# eval/ime-test.c. Not built by default:
#   cmake --build <dir> --target ime-test && <dir>/tools/autocorrect/ime-test
add_executable(ime-test EXCLUDE_FROM_ALL
    eval/ime-test.c
    im_bridge.cpp
    decide.c
    ${ENGINE}
)
target_include_directories(ime-test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../crates/plugin-runtime/include
)
target_link_libraries(ime-test PRIVATE sw::plugins m ${CMAKE_DL_LIBS})
target_compile_definitions(ime-test PRIVATE
    MYSHELL_WASM_LIB="${MYSHELL_WASM_LIB}"
    IME_STARTER_OUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../sdk/examples/ime-starter/out/org.example.lang.ime-starter"
    # FEATURES=faults sdk/examples/corrector-starter/build.sh build/corrector-faults
    CORRECTOR_STARTER_OUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../build/corrector-faults/org.example.lang.corrector-starter"
    # packages/lang-*/build.sh
    PACKS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../build/plugin-pkg"
    # packages/fetch-downloads.sh packages/lang-de-de
    DOWNLOADS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../build/pack-downloads"
)

# eval/ime-live-test.c (end to end inside the MyShell repo's wlroots
# compositor) isn't built here: it needs that compositor and protocol XMLs
# this repo doesn't carry.
