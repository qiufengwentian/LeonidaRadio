cmake_minimum_required(VERSION 3.24)

project(leonidaradio_offline_archive_tests LANGUAGES C CXX)

set(LEONIDARADIO_RESOURCES_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")

add_subdirectory("${LEONIDARADIO_RESOURCES_ROOT}/third_party/miniz" miniz)

add_library(leonidaradio_offline_archive STATIC
    "${LEONIDARADIO_RESOURCES_ROOT}/src/offline_archive.cpp"
)

target_include_directories(leonidaradio_offline_archive
    PUBLIC
        "${LEONIDARADIO_RESOURCES_ROOT}/include"
        "${LEONIDARADIO_RESOURCES_ROOT}/src"
)

target_compile_features(leonidaradio_offline_archive PUBLIC cxx_std_20)
target_link_libraries(leonidaradio_offline_archive PUBLIC miniz)

if(WIN32)
    target_compile_definitions(leonidaradio_offline_archive PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
    )
    if(MSVC)
        target_compile_options(leonidaradio_offline_archive PRIVATE /utf-8)
    endif()
endif()

add_executable(leonidaradio_offline_archive_tests
    offline_archive_tests.cpp
)

target_link_libraries(leonidaradio_offline_archive_tests PRIVATE
    leonidaradio_offline_archive
)

target_compile_definitions(leonidaradio_offline_archive_tests PRIVATE
    LEONIDARADIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output"
)

if(WIN32)
    target_compile_definitions(leonidaradio_offline_archive_tests PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
    )
    if(MSVC)
        target_compile_options(leonidaradio_offline_archive_tests PRIVATE /utf-8)
    endif()
endif()

enable_testing()
add_test(NAME leonidaradio_offline_archive_tests
    COMMAND leonidaradio_offline_archive_tests
)
