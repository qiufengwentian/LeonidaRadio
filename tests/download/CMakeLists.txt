cmake_minimum_required(VERSION 3.24)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(LEONIDARADIO_DOWNLOAD_STANDALONE ON)
else()
    set(LEONIDARADIO_DOWNLOAD_STANDALONE OFF)
endif()

if(LEONIDARADIO_DOWNLOAD_STANDALONE)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    if(POLICY CMP0141)
        cmake_policy(SET CMP0141 NEW)
        set(CMAKE_POLICY_DEFAULT_CMP0141 NEW CACHE STRING "" FORCE)
        set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
    else()
        set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
    endif()
    project(leonidaradio_download_tests LANGUAGES C CXX)
    if(MSVC AND CMAKE_VERSION VERSION_LESS 3.25)
        foreach(language C CXX)
            foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
                string(APPEND CMAKE_${language}_FLAGS_${config} " /Z7")
            endforeach()
        endforeach()
    endif()
endif()

get_filename_component(LEONIDARADIO_DOWNLOAD_REPO_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

if(NOT TARGET leonidaradio_resources)
    if(LEONIDARADIO_DOWNLOAD_STANDALONE)
        set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory("${LEONIDARADIO_DOWNLOAD_REPO_ROOT}/native/resources"
        leonidaradio_resources)
endif()

add_executable(leonidaradio_download_tests
    download_install_tests.cpp
)
target_include_directories(leonidaradio_download_tests PRIVATE
    "${LEONIDARADIO_DOWNLOAD_REPO_ROOT}/native/resources/src"
)
target_link_libraries(leonidaradio_download_tests PRIVATE
    leonidaradio_resources
    ws2_32
)
target_compile_definitions(leonidaradio_download_tests PRIVATE
    LEONIDARADIO_RESOURCES_FIXTURES_DIR="${LEONIDARADIO_DOWNLOAD_REPO_ROOT}/native/resources/tests/fixtures"
    LEONIDARADIO_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-output"
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(leonidaradio_download_tests PRIVATE /W4 /WX /utf-8)
endif()

enable_testing()
add_test(NAME leonidaradio_download_tests COMMAND leonidaradio_download_tests)
set_tests_properties(leonidaradio_download_tests PROPERTIES TIMEOUT 1800)
