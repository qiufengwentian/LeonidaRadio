cmake_minimum_required(VERSION 3.24)

project(leonidaradio_resources LANGUAGES CXX)

add_library(leonidaradio_resources STATIC
    src/subtitle_pack.cpp
    src/language_pack_catalog.cpp
    src/language_pack_manager.cpp
)

target_include_directories(leonidaradio_resources
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(leonidaradio_resources PUBLIC cxx_std_20)
target_compile_options(leonidaradio_resources PRIVATE /utf-8)

if(WIN32)
    target_link_libraries(leonidaradio_resources PUBLIC winsqlite3)
else()
    find_package(SQLite3 REQUIRED)
    target_link_libraries(leonidaradio_resources PUBLIC SQLite::SQLite3)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(leonidaradio_resources_tests
        tests/subtitle_pack_tests.cpp
    )
    target_link_libraries(leonidaradio_resources_tests PRIVATE leonidaradio_resources)
    target_compile_definitions(leonidaradio_resources_tests PRIVATE
        LEONIDARADIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output"
    )
    target_compile_options(leonidaradio_resources_tests PRIVATE /utf-8)
    add_test(NAME leonidaradio_resources_tests COMMAND leonidaradio_resources_tests)

    add_executable(leonidaradio_language_pack_catalog_tests
        tests/language_pack_catalog_tests.cpp
    )
    target_link_libraries(leonidaradio_language_pack_catalog_tests PRIVATE leonidaradio_resources)
    target_compile_definitions(leonidaradio_language_pack_catalog_tests PRIVATE
        LEONIDARADIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        LEONIDARADIO_REPO_ROOT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../.."
        LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output-catalog"
    )
    target_compile_options(leonidaradio_language_pack_catalog_tests PRIVATE /utf-8)
    add_test(NAME leonidaradio_language_pack_catalog_tests
             COMMAND leonidaradio_language_pack_catalog_tests)

    add_executable(leonidaradio_language_pack_manager_tests
        tests/language_pack_manager_tests.cpp
    )
    target_link_libraries(leonidaradio_language_pack_manager_tests PRIVATE leonidaradio_resources)
    target_compile_definitions(leonidaradio_language_pack_manager_tests PRIVATE
        LEONIDARADIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        LEONIDARADIO_REPO_ROOT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../.."
        LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output-manager"
    )
    target_compile_options(leonidaradio_language_pack_manager_tests PRIVATE /utf-8)
    add_test(NAME leonidaradio_language_pack_manager_tests
             COMMAND leonidaradio_language_pack_manager_tests)
endif()
