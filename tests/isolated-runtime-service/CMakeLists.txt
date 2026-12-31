cmake_minimum_required(VERSION 3.24)

set(CMAKE_POLICY_DEFAULT_CMP0141 NEW CACHE STRING "" FORCE)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded CACHE STRING "" FORCE)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "" FORCE)

project(leonidaradio_language_resource_service_tests LANGUAGES C CXX)

get_filename_component(SERVICE_WORKTREE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(_runtime_service_repo_root_default "${SERVICE_WORKTREE_ROOT}")
if(NOT EXISTS "${_runtime_service_repo_root_default}/.tmp/upstream-v1.4.2-check/index.json")
    get_filename_component(_nested_repo_root "${SERVICE_WORKTREE_ROOT}/../.." ABSOLUTE)
    if(EXISTS "${_nested_repo_root}/.tmp/upstream-v1.4.2-check/index.json")
        set(_runtime_service_repo_root_default "${_nested_repo_root}")
    endif()
endif()
set(LEONIDARADIO_RUNTIME_SERVICE_REPO_ROOT
    "${_runtime_service_repo_root_default}"
    CACHE PATH
    "含 .tmp 官方输入的主仓库根；自动识别主根与 .worktrees 布局，也可显式覆盖")
get_filename_component(REPO_ROOT "${LEONIDARADIO_RUNTIME_SERVICE_REPO_ROOT}" ABSOLUTE)
set(CMAKE_C_FLAGS_DEBUG "/Ob0 /Od /RTC1")
set(CMAKE_CXX_FLAGS_DEBUG "/Ob0 /Od /RTC1")
set(CMAKE_C_FLAGS_RELEASE "/O2 /Ob2 /DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "/O2 /Ob2 /DNDEBUG")
set(CMAKE_C_FLAGS_RELWITHDEBINFO "/O2 /Ob1 /DNDEBUG")
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "/O2 /Ob1 /DNDEBUG")
set(LEONIDARADIO_RESOURCES_INCLUDE "${SERVICE_WORKTREE_ROOT}/native/resources/include")
set(LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_ROOT
    "${CMAKE_CURRENT_BINARY_DIR}/service-output"
    CACHE PATH
    "测试临时输出根；可配置到空间充足的短路径，避免 Win32 MAX_PATH 干扰官方导入验证")

set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${SERVICE_WORKTREE_ROOT}/native/resources" leonidaradio_resources)
target_include_directories(leonidaradio_resources PUBLIC "${LEONIDARADIO_RESOURCES_INCLUDE}")
add_subdirectory("${SERVICE_WORKTREE_ROOT}/native/hud" leonidaradio_hud)
add_subdirectory("${SERVICE_WORKTREE_ROOT}/native/settings" leonidaradio_settings)

add_library(leonidaradio_language_resource_service STATIC
    "${SERVICE_WORKTREE_ROOT}/src/runtime/language_resource_service.cpp"
)
target_include_directories(leonidaradio_language_resource_service PUBLIC
    "${SERVICE_WORKTREE_ROOT}/src"
    "${SERVICE_WORKTREE_ROOT}/src/runtime"
    "${SERVICE_WORKTREE_ROOT}/native/settings/include"
    "${SERVICE_WORKTREE_ROOT}/native/hud/include"
    "${LEONIDARADIO_RESOURCES_INCLUDE}"
)
target_compile_features(leonidaradio_language_resource_service PUBLIC cxx_std_20)
target_compile_definitions(leonidaradio_language_resource_service PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
)
target_link_libraries(leonidaradio_language_resource_service PUBLIC
    leonidaradio_resources
    bcrypt
)
if(MSVC)
    target_compile_options(leonidaradio_language_resource_service PRIVATE /W4 /WX /utf-8)
endif()

add_executable(leonidaradio_language_resource_service_tests
    "${SERVICE_WORKTREE_ROOT}/tests/language_resource_service_tests.cpp"
)
add_library(leonidaradio_service_fixture_dll SHARED
    "${CMAKE_CURRENT_SOURCE_DIR}/service_fixture_dll.cpp"
)
set_target_properties(leonidaradio_service_fixture_dll PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixture"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fixture/lib"
)
target_compile_options(leonidaradio_service_fixture_dll PRIVATE /W4 /WX /utf-8)
add_dependencies(leonidaradio_language_resource_service_tests leonidaradio_service_fixture_dll)
set_target_properties(leonidaradio_language_resource_service_tests PROPERTIES
    OUTPUT_NAME "leonidaradio_language_resource_service_tests"
)
target_link_libraries(leonidaradio_language_resource_service_tests PRIVATE
    leonidaradio_language_resource_service
    leonidaradio_settings
    # 受控发行源测试在本机起 loopback HTTP 服务，需要 winsock 导入库。
    ws2_32
)
target_compile_definitions(leonidaradio_language_resource_service_tests PRIVATE
    LEONIDARADIO_RUNTIME_SERVICE_SOURCE_DIR="${SERVICE_WORKTREE_ROOT}"
    LEONIDARADIO_RUNTIME_SERVICE_REPO_ROOT="${REPO_ROOT}"
    LEONIDARADIO_RUNTIME_SERVICE_WORKTREE_ROOT="${SERVICE_WORKTREE_ROOT}"
    LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_DIR="${LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_ROOT}"
    LEONIDARADIO_RUNTIME_SERVICE_FIXTURE_DLL="$<TARGET_FILE:leonidaradio_service_fixture_dll>"
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(leonidaradio_language_resource_service_tests PRIVATE /W4 /WX /utf-8)
endif()

enable_testing()
add_test(NAME leonidaradio_language_resource_service_tests
         COMMAND leonidaradio_language_resource_service_tests)
set(_runtime_service_test_env
    "LEONIDARADIO_RUNTIME_SERVICE_SOURCE_DIR=${SERVICE_WORKTREE_ROOT};LEONIDARADIO_RUNTIME_SERVICE_REPO_ROOT=${REPO_ROOT};LEONIDARADIO_RUNTIME_SERVICE_WORKTREE_ROOT=${SERVICE_WORKTREE_ROOT};LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_DIR=${LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_ROOT}")
set_tests_properties(leonidaradio_language_resource_service_tests PROPERTIES
    ENVIRONMENT "${_runtime_service_test_env}")
foreach(_scenario IN ITEMS i16-check i16-update i16-interrupt i16-reject i16-remove i52-override-seam)
    add_test(NAME "leonidaradio_language_resource_service_tests.${_scenario}"
             COMMAND leonidaradio_language_resource_service_tests "${_scenario}")
    set_tests_properties("leonidaradio_language_resource_service_tests.${_scenario}" PROPERTIES
        ENVIRONMENT "${_runtime_service_test_env}")
endforeach()
