cmake_minimum_required(VERSION 3.24)

project(leonidaradio_offline_pack_import_tests LANGUAGES C CXX)

set(LEONIDARADIO_RESOURCES_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../native/resources")

add_subdirectory("${LEONIDARADIO_RESOURCES_ROOT}/third_party/miniz" miniz)

add_library(leonidaradio_offline_pack_import STATIC
    "${LEONIDARADIO_RESOURCES_ROOT}/src/offline_archive.cpp"
    "${LEONIDARADIO_RESOURCES_ROOT}/src/language_pack_catalog.cpp"
    "${LEONIDARADIO_RESOURCES_ROOT}/src/subtitle_pack.cpp"
    "${LEONIDARADIO_RESOURCES_ROOT}/src/offline_pack_import.cpp"
)

target_include_directories(leonidaradio_offline_pack_import
    PUBLIC
        "${LEONIDARADIO_RESOURCES_ROOT}/include"
    PRIVATE
        "${LEONIDARADIO_RESOURCES_ROOT}/src"
)

target_compile_features(leonidaradio_offline_pack_import PUBLIC cxx_std_20)
target_link_libraries(leonidaradio_offline_pack_import PUBLIC miniz)

if(WIN32)
    target_link_libraries(leonidaradio_offline_pack_import PUBLIC winsqlite3 bcrypt)
    target_compile_definitions(leonidaradio_offline_pack_import PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
    )
else()
    find_package(SQLite3 REQUIRED)
    target_link_libraries(leonidaradio_offline_pack_import PUBLIC SQLite::SQLite3)
endif()

if(MSVC)
    target_compile_options(leonidaradio_offline_pack_import PRIVATE /utf-8)
endif()

add_executable(leonidaradio_offline_pack_import_tests
    offline_pack_import_tests.cpp
)

target_link_libraries(leonidaradio_offline_pack_import_tests PRIVATE
    leonidaradio_offline_pack_import
    miniz
)

target_include_directories(leonidaradio_offline_pack_import_tests PRIVATE
    "${LEONIDARADIO_RESOURCES_ROOT}/src"
)

target_compile_definitions(leonidaradio_offline_pack_import_tests PRIVATE
    LEONIDARADIO_RESOURCES_ROOT="${LEONIDARADIO_RESOURCES_ROOT}"
    LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output"
)

if(WIN32)
    target_compile_definitions(leonidaradio_offline_pack_import_tests PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
    )
endif()

if(MSVC)
    target_compile_options(leonidaradio_offline_pack_import_tests PRIVATE /utf-8)
endif()

enable_testing()
add_test(NAME leonidaradio_offline_pack_import_tests
         COMMAND leonidaradio_offline_pack_import_tests)
