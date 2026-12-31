# Reading out and dictation (docs/speech.md): the settings file, and Speech Dispatcher's protocol. Nothing of the core, no library.
add_library(sw_speech STATIC speech/ssip.cpp speech/speaker.cpp)
add_library(sw::speech ALIAS sw_speech)
sw_apply_lib_defaults(sw_speech)
target_include_directories(sw_speech PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
find_package(Threads REQUIRED)
target_link_libraries(sw_speech PUBLIC sw::util Threads::Threads)

if(BUILD_TESTING OR MYSHELL_TESTS)
    add_executable(ssip_test tests/ssip_test.cpp)
    target_link_libraries(ssip_test PRIVATE sw::speech)
    target_compile_options(ssip_test PRIVATE -Wall -Wextra)
    add_test(NAME ssip COMMAND ssip_test)
endif()
