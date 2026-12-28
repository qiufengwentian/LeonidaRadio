cmake_minimum_required(VERSION 3.24)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(LEONIDARADIO_DOWNLOAD_STANDALONE ON)
    set(CMAKE_POLICY_DEFAULT_CMP0141 NEW CACHE STRING "" FORCE)
else()
    set(LEONIDARADIO_DOWNLOAD_STANDALONE OFF)
endif()

# 这些变量在独立构建时置于 project() 之前，使编译器探测同样使用 /Z7，
# 不依赖本机 PDB 管理器配置；静态 CRT 与主根保持一致，避免 C1902。
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
set(CMAKE_C_FLAGS_DEBUG "/Z7 /Ob0 /Od /RTC1")
set(CMAKE_CXX_FLAGS_DEBUG "/Z7 /Ob0 /Od /RTC1")
set(CMAKE_C_FLAGS_RELEASE "/Z7 /O2 /Ob2 /DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "/Z7 /O2 /Ob2 /DNDEBUG")

if(LEONIDARADIO_DOWNLOAD_STANDALONE)
    project(leonidaradio_download_tests LANGUAGES C CXX)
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
