cmake_minimum_required(VERSION 3.24)

project(leonidaradio_resources LANGUAGES C CXX)

option(LEONIDARADIO_RADIO_CANDIDATE_REPLAY_CLI
    "Build the opt-in offline radio candidate replay diagnostic" OFF)

add_library(leonidaradio_resources STATIC
    src/subtitle_pack.cpp
    src/language_pack_catalog.cpp
    src/offline_archive.cpp
    src/offline_pack_import.cpp
    src/language_pack_manager.cpp
    src/release_catalog.cpp
    src/pack_download.cpp
)

add_subdirectory(third_party/miniz miniz)

target_include_directories(leonidaradio_resources
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(leonidaradio_resources PUBLIC cxx_std_20)
target_compile_options(leonidaradio_resources PRIVATE /utf-8)
target_compile_definitions(leonidaradio_resources PRIVATE NOMINMAX)
target_link_libraries(leonidaradio_resources PUBLIC miniz)

if(WIN32)
    target_link_libraries(leonidaradio_resources PUBLIC winsqlite3 bcrypt winhttp)
else()
    find_package(SQLite3 REQUIRED)
    target_link_libraries(leonidaradio_resources PUBLIC SQLite::SQLite3)
endif()

if(LEONIDARADIO_RADIO_CANDIDATE_REPLAY_CLI)
    add_executable(leonidaradio_radio_candidate_replay_cli
        tools/radio_candidate_replay_cli.cpp
        src/radio_candidate_replay.cpp
    )
    target_link_libraries(leonidaradio_radio_candidate_replay_cli PRIVATE leonidaradio_resources)
    target_compile_definitions(leonidaradio_radio_candidate_replay_cli PRIVATE
        LEONIDARADIO_RADIO_CANDIDATE_REPLAY_OPT_IN=1
    )
    target_compile_options(leonidaradio_radio_candidate_replay_cli PRIVATE /utf-8)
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

    add_executable(leonidaradio_radio_candidate_replay_tests
        tests/radio_candidate_replay_tests.cpp
        src/radio_candidate_replay.cpp
    )
    target_link_libraries(leonidaradio_radio_candidate_replay_tests PRIVATE leonidaradio_resources)
    target_compile_definitions(leonidaradio_radio_candidate_replay_tests PRIVATE
        LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output-candidate-replay"
    )
    target_compile_options(leonidaradio_radio_candidate_replay_tests PRIVATE /utf-8)
    add_test(NAME leonidaradio_radio_candidate_replay_tests
             COMMAND leonidaradio_radio_candidate_replay_tests)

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

    add_executable(leonidaradio_offline_archive_tests
        tests/offline_archive_tests.cpp
    )
    target_link_libraries(leonidaradio_offline_archive_tests PRIVATE
        leonidaradio_resources
    )
    target_compile_definitions(leonidaradio_offline_archive_tests PRIVATE
        LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output-archive"
    )
    target_compile_options(leonidaradio_offline_archive_tests PRIVATE /utf-8)
    add_test(NAME leonidaradio_offline_archive_tests
             COMMAND leonidaradio_offline_archive_tests)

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
    add_test(NAME leonidaradio_language_pack_manager_tests.remove-managed
             COMMAND leonidaradio_language_pack_manager_tests remove-managed)

    add_executable(leonidaradio_offline_pack_import_tests
        ../../tests/import/offline_pack_import_tests.cpp
    )
    target_link_libraries(leonidaradio_offline_pack_import_tests PRIVATE
        leonidaradio_resources
    )
    target_include_directories(leonidaradio_offline_pack_import_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(leonidaradio_offline_pack_import_tests PRIVATE
        LEONIDARADIO_RESOURCES_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
        LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_BINARY_DIR}/t13"
    )
    target_compile_options(leonidaradio_offline_pack_import_tests PRIVATE /utf-8)
    add_test(NAME leonidaradio_offline_pack_import_tests
             COMMAND leonidaradio_offline_pack_import_tests)
endif()
