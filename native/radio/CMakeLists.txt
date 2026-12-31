cmake_minimum_required(VERSION 3.24)

project(leonidaradio_radio LANGUAGES CXX)

option(LEONIDARADIO_EXPERIMENTAL_PROBE
    "Build the standalone, read-only radio observation probe (never part of the production ASI)"
    OFF)
option(LEONIDARADIO_NATIVE_SAMPLER
    "Build the explicitly opt-in standalone GET_MUSIC_PLAYTIME diagnostic ASI (never part of production)"
    OFF)
option(LEONIDARADIO_RADIO_AUTO_PROBE
    "Build the explicitly opt-in standalone nativeWatch and active-query diagnostic ASI (never part of production)"
    OFF)
option(LEONIDARADIO_RADIO_AUTO_PROBE_CAPTION_PREVIEW
    "Build the explicitly opt-in standalone radio candidate caption comparison ASI (never part of production)"
    OFF)

add_library(leonidaradio_radio STATIC
    src/radio_playback.cpp
)
target_include_directories(leonidaradio_radio PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(leonidaradio_radio PUBLIC cxx_std_20)
if(WIN32)
    target_compile_definitions(leonidaradio_radio PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(leonidaradio_radio PRIVATE /W4 /WX /utf-8)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(leonidaradio_radio_tests
        tests/radio_provider_tests.cpp
    )
    target_link_libraries(leonidaradio_radio_tests PRIVATE leonidaradio_radio)
    target_compile_definitions(leonidaradio_radio_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(leonidaradio_radio_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_radio_tests COMMAND leonidaradio_radio_tests)
    set_tests_properties(leonidaradio_radio_tests PROPERTIES TIMEOUT 30)

    add_executable(leonidaradio_radio_native_sampler_tests
        tests/radio_native_sampler_tests.cpp
        src/radio_native_sampler.cpp
    )
    target_include_directories(leonidaradio_radio_native_sampler_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_features(leonidaradio_radio_native_sampler_tests PRIVATE cxx_std_20)
    target_compile_definitions(leonidaradio_radio_native_sampler_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(leonidaradio_radio_native_sampler_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_radio_native_sampler_tests
        COMMAND leonidaradio_radio_native_sampler_tests)
    set_tests_properties(leonidaradio_radio_native_sampler_tests PROPERTIES TIMEOUT 30)

    add_executable(leonidaradio_radio_auto_probe_tests
        tests/radio_auto_probe_tests.cpp
        src/radio_auto_probe.cpp
        src/radio_auto_probe_caption_preview.cpp
    )
    target_include_directories(leonidaradio_radio_auto_probe_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/native/hud/include
        ${CMAKE_SOURCE_DIR}/native/resources/include
        ${CMAKE_SOURCE_DIR}/native/resources/src
        "${LEONIDARADIO_VICEHOOK_SDK}/inc")
    target_compile_features(leonidaradio_radio_auto_probe_tests PRIVATE cxx_std_20)
    target_link_libraries(leonidaradio_radio_auto_probe_tests PRIVATE
        leonidaradio_hud leonidaradio_resources)
    target_compile_definitions(leonidaradio_radio_auto_probe_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_radio_auto_probe_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_radio_auto_probe_tests
        COMMAND leonidaradio_radio_auto_probe_tests)
    set_tests_properties(leonidaradio_radio_auto_probe_tests PROPERTIES TIMEOUT 30)

    # The caption preview regression needs the authorized upstream release
    # package, so it lives in its own target. A clone without that package
    # reports the CTest skip code instead of failing the fake-host regression.
    add_executable(leonidaradio_radio_auto_probe_caption_tests
        tests/radio_auto_probe_caption_tests.cpp
        src/radio_auto_probe_caption_preview.cpp
    )
    target_include_directories(leonidaradio_radio_auto_probe_caption_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/native/hud/include
        ${CMAKE_SOURCE_DIR}/native/resources/include
        ${CMAKE_SOURCE_DIR}/native/resources/src)
    target_compile_features(leonidaradio_radio_auto_probe_caption_tests PRIVATE cxx_std_20)
    target_link_libraries(leonidaradio_radio_auto_probe_caption_tests PRIVATE
        leonidaradio_hud leonidaradio_resources)
    target_compile_definitions(leonidaradio_radio_auto_probe_caption_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
        LEONIDARADIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../..")
    target_compile_options(leonidaradio_radio_auto_probe_caption_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_radio_auto_probe_caption_tests
        COMMAND leonidaradio_radio_auto_probe_caption_tests)
    set_tests_properties(leonidaradio_radio_auto_probe_caption_tests PROPERTIES
        TIMEOUT 30
        SKIP_RETURN_CODE 77)
endif()

if(LEONIDARADIO_RADIO_AUTO_PROBE_CAPTION_PREVIEW)
    if(NOT WIN32)
        message(FATAL_ERROR "The radio auto probe caption preview targets Windows x64 only")
    endif()
    if(NOT LEONIDARADIO_VICEHOOK_SDK)
        message(FATAL_ERROR "Pass -DLEONIDARADIO_VICEHOOK_SDK=<ViceHook SDK directory>")
    endif()
    add_library(LeonidaRadioAutoProbeCaptionPreview SHARED
        src/radio_auto_probe_caption_preview_asi.cpp
        src/radio_auto_probe_caption_preview.cpp
        src/radio_auto_probe.cpp
    )
    set_target_properties(LeonidaRadioAutoProbeCaptionPreview PROPERTIES SUFFIX ".asi")
    target_include_directories(LeonidaRadioAutoProbeCaptionPreview PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/native/hud/include
        ${CMAKE_SOURCE_DIR}/native/resources/include
        ${CMAKE_SOURCE_DIR}/native/resources/src
        "${LEONIDARADIO_VICEHOOK_SDK}/inc")
    target_compile_features(LeonidaRadioAutoProbeCaptionPreview PRIVATE cxx_std_20)
    target_link_libraries(LeonidaRadioAutoProbeCaptionPreview PRIVATE
        leonidaradio_hud leonidaradio_resources
        "${LEONIDARADIO_VICEHOOK_SDK}/lib/ViceHook.lib")
    target_compile_definitions(LeonidaRadioAutoProbeCaptionPreview PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(LeonidaRadioAutoProbeCaptionPreview PRIVATE /W4 /WX /utf-8)
    add_custom_command(TARGET LeonidaRadioAutoProbeCaptionPreview POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:LeonidaRadioAutoProbeCaptionPreview>"
            "${CMAKE_BINARY_DIR}/LeonidaRadioAutoProbe.asi"
        VERBATIM)
endif()

if(LEONIDARADIO_RADIO_AUTO_PROBE)
    if(NOT WIN32)
        message(FATAL_ERROR "The radio auto probe targets Windows x64 only")
    endif()
    if(NOT LEONIDARADIO_VICEHOOK_SDK)
        message(FATAL_ERROR "Pass -DLEONIDARADIO_VICEHOOK_SDK=<ViceHook SDK directory>")
    endif()
    add_library(LeonidaRadioAutoProbe SHARED
        src/radio_auto_probe_asi.cpp
        src/radio_auto_probe.cpp
    )
    set_target_properties(LeonidaRadioAutoProbe PROPERTIES SUFFIX ".asi")
    target_include_directories(LeonidaRadioAutoProbe PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${LEONIDARADIO_VICEHOOK_SDK}/inc")
    target_compile_features(LeonidaRadioAutoProbe PRIVATE cxx_std_20)
    target_link_libraries(LeonidaRadioAutoProbe PRIVATE
        "${LEONIDARADIO_VICEHOOK_SDK}/lib/ViceHook.lib")
    target_compile_definitions(LeonidaRadioAutoProbe PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(LeonidaRadioAutoProbe PRIVATE /W4 /WX /utf-8)
endif()

if(LEONIDARADIO_NATIVE_SAMPLER)
    if(NOT WIN32)
        message(FATAL_ERROR "The native radio sampler targets Windows x64 only")
    endif()
    if(NOT LEONIDARADIO_VICEHOOK_SDK)
        message(FATAL_ERROR "Pass -DLEONIDARADIO_VICEHOOK_SDK=<ViceHook SDK directory>")
    endif()
    add_library(LeonidaRadioNativeSampler SHARED
        src/radio_native_sampler_asi.cpp
        src/radio_native_sampler.cpp
    )
    set_target_properties(LeonidaRadioNativeSampler PROPERTIES SUFFIX ".asi")
    target_include_directories(LeonidaRadioNativeSampler PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        "${LEONIDARADIO_VICEHOOK_SDK}/inc")
    target_compile_features(LeonidaRadioNativeSampler PRIVATE cxx_std_20)
    target_link_libraries(LeonidaRadioNativeSampler PRIVATE
        "${LEONIDARADIO_VICEHOOK_SDK}/lib/ViceHook.lib")
    target_compile_definitions(LeonidaRadioNativeSampler PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(LeonidaRadioNativeSampler PRIVATE /W4 /WX /utf-8)
endif()

if(LEONIDARADIO_EXPERIMENTAL_PROBE)
    if(NOT WIN32)
        message(FATAL_ERROR "The read-only radio probe targets Windows x64 only")
    endif()
    add_executable(leonidaradio_radio_probe
        src/radio_probe.cpp
        src/radio_probe_main.cpp
    )
    target_include_directories(leonidaradio_radio_probe PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(leonidaradio_radio_probe PRIVATE cxx_std_20)
    target_compile_definitions(leonidaradio_radio_probe PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(leonidaradio_radio_probe PRIVATE /W4 /WX /utf-8)
    target_link_libraries(leonidaradio_radio_probe PRIVATE bcrypt)
    if(BUILD_TESTING)
        add_executable(leonidaradio_radio_probe_tests
            tests/radio_probe_tests.cpp
            src/radio_probe.cpp
        )
        target_include_directories(leonidaradio_radio_probe_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_compile_definitions(leonidaradio_radio_probe_tests PRIVATE
            NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
        target_compile_options(leonidaradio_radio_probe_tests PRIVATE /W4 /WX /utf-8)
        add_test(NAME leonidaradio_radio_probe_tests COMMAND leonidaradio_radio_probe_tests)
        set_tests_properties(leonidaradio_radio_probe_tests PROPERTIES TIMEOUT 30)
    endif()
endif()
