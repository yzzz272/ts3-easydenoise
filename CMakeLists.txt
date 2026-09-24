cmake_minimum_required(VERSION 3.20)

project(TeamspeakRNoise VERSION 0.10.0 LANGUAGES C CXX)

configure_file(
    packaging/package.ini.in
    "${CMAKE_CURRENT_BINARY_DIR}/package.ini"
    @ONLY
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(TEAMSRN_BUILD_TESTS "Build unit tests" ON)
option(TEAMSRN_BUILD_BENCHMARKS "Build performance benchmarks" ON)
set(TEAMSRN_TS3_SDK_ROOT "" CACHE PATH
    "Path to the TeamSpeak 3 Client Plugin SDK checkout (tag 26)")

if(NOT TEAMSRN_TS3_SDK_ROOT)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include/ts3_functions.h")
        set(TEAMSRN_TS3_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/sdk")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/include/ts3_functions.h")
        # Supports an SDK checkout placed directly in the source tree while
        # developing locally; /include is ignored and is not redistributed.
        set(TEAMSRN_TS3_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
endif()

if(NOT EXISTS "${TEAMSRN_TS3_SDK_ROOT}/include/ts3_functions.h")
    message(FATAL_ERROR
        "TeamSpeak 3 Plugin SDK headers were not found. Check out SDK tag 26 "
        "into '${CMAKE_CURRENT_SOURCE_DIR}/sdk' or set "
        "TEAMSRN_TS3_SDK_ROOT to the SDK checkout directory.")
endif()
set(TEAMSRN_TS3_SDK_INCLUDE_DIR "${TEAMSRN_TS3_SDK_ROOT}/include")

add_library(rnnoise STATIC
    third_party/rnnoise/src/celt_lpc.c
    third_party/rnnoise/src/denoise.c
    third_party/rnnoise/src/kiss_fft.c
    third_party/rnnoise/src/pitch.c
    third_party/rnnoise/src/rnn.c
    third_party/rnnoise/src/rnn_data.c
    third_party/rnnoise/src/rnn_reader.c
)

target_include_directories(rnnoise PUBLIC
    third_party/rnnoise/include
    third_party/rnnoise/src
)

target_compile_definitions(rnnoise PRIVATE
    RNNOISE_BUILD
    _CRT_SECURE_NO_WARNINGS
    _USE_MATH_DEFINES
    M_PI=3.14159265358979323846
)

if(MSVC)
    target_compile_options(rnnoise PRIVATE /wd4244 /wd4267 /wd4305)
endif()

add_library(teamspeak_rnoise MODULE
    src/audio_processor.cpp
    src/command_parser.cpp
    src/config_store.cpp
    src/playback_list_window.cpp
    src/playback_router.cpp
    src/plugin_entry.cpp
    src/suppression_mode.cpp
    src/suppression_post_processor.cpp
)

set_target_properties(teamspeak_rnoise PROPERTIES
    OUTPUT_NAME "teamspeak_rnoise"
    PREFIX ""
)

target_include_directories(teamspeak_rnoise PRIVATE
    "${TEAMSRN_TS3_SDK_INCLUDE_DIR}"
    src
)

target_link_libraries(teamspeak_rnoise PRIVATE rnnoise)

if(WIN32)
    target_link_libraries(teamspeak_rnoise PRIVATE user32 gdi32)
endif()

target_compile_definitions(teamspeak_rnoise PRIVATE
    _CRT_SECURE_NO_WARNINGS
    TEAMSRN_VERSION="${PROJECT_VERSION}"
    WIN32_LEAN_AND_MEAN
)

if(MSVC)
    target_compile_options(teamspeak_rnoise PRIVATE /W4 /permissive-)
else()
    target_compile_options(teamspeak_rnoise PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(TEAMSRN_BUILD_TESTS)
    enable_testing()

    add_executable(audio_processor_tests
        tests/audio_processor_tests.cpp
        src/audio_processor.cpp
        src/command_parser.cpp
        src/playback_router.cpp
        src/suppression_mode.cpp
        src/suppression_post_processor.cpp
    )

    target_include_directories(audio_processor_tests PRIVATE
        "${TEAMSRN_TS3_SDK_INCLUDE_DIR}"
        src
        third_party/rnnoise/include
    )

    target_link_libraries(audio_processor_tests PRIVATE rnnoise)

    if(MSVC)
        target_compile_options(audio_processor_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(audio_processor_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME audio_processor_tests COMMAND audio_processor_tests)

    add_executable(config_store_tests
        tests/config_store_tests.cpp
        src/config_store.cpp
        src/suppression_mode.cpp
    )
    target_include_directories(config_store_tests PRIVATE
        "${TEAMSRN_TS3_SDK_INCLUDE_DIR}"
        src
        third_party/rnnoise/include
    )
    if(MSVC)
        target_compile_options(config_store_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(config_store_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME config_store_tests COMMAND config_store_tests)

    add_executable(suppression_post_processor_tests
        tests/suppression_post_processor_tests.cpp
        src/suppression_mode.cpp
        src/suppression_post_processor.cpp
    )
    target_include_directories(suppression_post_processor_tests PRIVATE src)
    if(MSVC)
        target_compile_options(suppression_post_processor_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(suppression_post_processor_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME suppression_post_processor_tests COMMAND suppression_post_processor_tests)

    if(TEAMSRN_BUILD_BENCHMARKS)
        add_executable(audio_processor_benchmark
            tests/audio_processor_benchmark.cpp
            src/audio_processor.cpp
            src/suppression_mode.cpp
            src/suppression_post_processor.cpp
        )
        target_include_directories(audio_processor_benchmark PRIVATE
            "${TEAMSRN_TS3_SDK_INCLUDE_DIR}"
            src
            third_party/rnnoise/include
        )
        target_link_libraries(audio_processor_benchmark PRIVATE rnnoise)
        if(MSVC)
            target_compile_options(audio_processor_benchmark PRIVATE /W4 /permissive-)
        else()
            target_compile_options(audio_processor_benchmark PRIVATE -Wall -Wextra -Wpedantic)
        endif()
    endif()

    if(WIN32)
        add_executable(plugin_ui_smoke_tests tests/plugin_ui_smoke_tests.cpp)
        target_compile_definitions(plugin_ui_smoke_tests PRIVATE WIN32_LEAN_AND_MEAN)
        target_link_libraries(plugin_ui_smoke_tests PRIVATE user32 gdi32)
        if(MSVC)
            target_compile_options(plugin_ui_smoke_tests PRIVATE /W4 /permissive-)
        else()
            target_compile_options(plugin_ui_smoke_tests PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        add_test(NAME plugin_ui_smoke_tests COMMAND plugin_ui_smoke_tests $<TARGET_FILE:teamspeak_rnoise>)

        add_executable(plugin_integration_tests tests/plugin_integration_tests.cpp)
        target_include_directories(plugin_integration_tests PRIVATE
            "${TEAMSRN_TS3_SDK_INCLUDE_DIR}"
        )
        target_compile_definitions(plugin_integration_tests PRIVATE WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(plugin_integration_tests PRIVATE /W4 /permissive-)
        else()
            target_compile_options(plugin_integration_tests PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        add_test(NAME plugin_integration_tests COMMAND plugin_integration_tests $<TARGET_FILE:teamspeak_rnoise>)
    endif()
endif()
