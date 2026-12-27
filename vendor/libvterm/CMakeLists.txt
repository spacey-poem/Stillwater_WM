# libvterm (README.stillwater): a static library, linked only by what draws a terminal.
cmake_minimum_required(VERSION 3.16)
add_library(vterm STATIC
    src/encoding.c
    src/keyboard.c
    src/mouse.c
    src/parser.c
    src/pen.c
    src/screen.c
    src/state.c
    src/unicode.c
    src/vterm.c
)
set_target_properties(vterm PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)
target_include_directories(vterm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(vterm PRIVATE -w)   # upstream's code (two fixes: README.stillwater): its warnings aren't ours to fix
