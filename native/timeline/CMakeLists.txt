cmake_minimum_required(VERSION 3.24)

project(leonidaradio_timeline LANGUAGES CXX)

if(NOT TARGET leonidaradio_resources)
    add_subdirectory(../resources "${CMAKE_CURRENT_BINARY_DIR}/resources")
endif()
if(NOT TARGET leonidaradio_hud)
    add_subdirectory(../hud "${CMAKE_CURRENT_BINARY_DIR}/hud")
endif()

add_library(leonidaradio_timeline STATIC
    src/timeline_runtime.cpp
)
target_include_directories(leonidaradio_timeline PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(leonidaradio_timeline PUBLIC cxx_std_20)
target_link_libraries(leonidaradio_timeline PUBLIC
    leonidaradio_resources
    leonidaradio_hud
    leonidaradio_settings
)
if(WIN32)
    target_compile_definitions(leonidaradio_timeline PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_timeline PRIVATE /W4 /WX /utf-8)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(leonidaradio_timeline_tests
        tests/timeline_runtime_tests.cpp
    )
    target_link_libraries(leonidaradio_timeline_tests PRIVATE leonidaradio_timeline)
    target_compile_definitions(leonidaradio_timeline_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
        LEONIDARADIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../.."
        LEONIDARADIO_TIMELINE_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output"
    )
    target_compile_options(leonidaradio_timeline_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_timeline_tests COMMAND leonidaradio_timeline_tests)
    set_tests_properties(leonidaradio_timeline_tests PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../..")
endif()
