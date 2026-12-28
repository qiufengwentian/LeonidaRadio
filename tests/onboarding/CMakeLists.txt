cmake_minimum_required(VERSION 3.24)

set(CMAKE_POLICY_DEFAULT_CMP0141 NEW CACHE STRING "" FORCE)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded CACHE STRING "" FORCE)

project(leonidaradio_onboarding_tests LANGUAGES C CXX)

get_filename_component(ONBOARDING_WORKTREE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(_onboarding_repo_root_default "${ONBOARDING_WORKTREE_ROOT}")
if(NOT EXISTS "${_onboarding_repo_root_default}/.tmp/upstream-v1.4.2-check/index.json")
    get_filename_component(_nested_repo_root "${ONBOARDING_WORKTREE_ROOT}/../.." ABSOLUTE)
    if(EXISTS "${_nested_repo_root}/.tmp/upstream-v1.4.2-check/index.json")
        set(_onboarding_repo_root_default "${_nested_repo_root}")
    endif()
endif()
set(LEONIDARADIO_ONBOARDING_REPO_ROOT
    "${_onboarding_repo_root_default}"
    CACHE PATH
    "含 .tmp 官方输入的主仓库根；自动识别主根与 .worktrees 布局")
get_filename_component(REPO_ROOT "${LEONIDARADIO_ONBOARDING_REPO_ROOT}" ABSOLUTE)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_C_FLAGS_DEBUG "/Z7 /Ob0 /Od /RTC1")
set(CMAKE_CXX_FLAGS_DEBUG "/Z7 /Ob0 /Od /RTC1")
set(CMAKE_C_FLAGS_RELEASE "/Z7 /O2 /Ob2 /DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "/Z7 /O2 /Ob2 /DNDEBUG")
if(MSVC)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} /Z7")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /Z7")
endif()

set(LEONIDARADIO_RESOURCES_INCLUDE "${ONBOARDING_WORKTREE_ROOT}/native/resources/include")
set(LEONIDARADIO_ONBOARDING_OUTPUT_ROOT
    "${CMAKE_CURRENT_BINARY_DIR}/onboarding-output"
    CACHE PATH
    "测试临时输出根；可配置到空间充足的短路径")

set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${ONBOARDING_WORKTREE_ROOT}/native/resources" leonidaradio_resources)
target_include_directories(leonidaradio_resources PUBLIC "${LEONIDARADIO_RESOURCES_INCLUDE}")
add_subdirectory("${ONBOARDING_WORKTREE_ROOT}/native/hud" leonidaradio_hud)
add_subdirectory("${ONBOARDING_WORKTREE_ROOT}/native/settings" leonidaradio_settings)

add_library(leonidaradio_onboarding_service STATIC
    "${ONBOARDING_WORKTREE_ROOT}/src/runtime/language_resource_service.cpp"
    "${ONBOARDING_WORKTREE_ROOT}/src/runtime/supported_resource_identity.cpp"
)
target_include_directories(leonidaradio_onboarding_service PUBLIC
    "${ONBOARDING_WORKTREE_ROOT}/src"
    "${ONBOARDING_WORKTREE_ROOT}/src/runtime"
    "${ONBOARDING_WORKTREE_ROOT}/native/settings/include"
    "${ONBOARDING_WORKTREE_ROOT}/native/hud/include"
    "${LEONIDARADIO_RESOURCES_INCLUDE}"
)
target_compile_features(leonidaradio_onboarding_service PUBLIC cxx_std_20)
target_compile_definitions(leonidaradio_onboarding_service PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
)
target_link_libraries(leonidaradio_onboarding_service PUBLIC
    leonidaradio_resources
    bcrypt
)
if(MSVC)
    target_compile_options(leonidaradio_onboarding_service PRIVATE /W4 /WX /utf-8)
endif()

add_executable(leonidaradio_onboarding_tests
    "${CMAKE_CURRENT_SOURCE_DIR}/onboarding_tests.cpp"
)
target_link_libraries(leonidaradio_onboarding_tests PRIVATE
    leonidaradio_onboarding_service
    leonidaradio_settings
)
target_compile_definitions(leonidaradio_onboarding_tests PRIVATE
    LEONIDARADIO_ONBOARDING_SOURCE_DIR="${ONBOARDING_WORKTREE_ROOT}"
    LEONIDARADIO_ONBOARDING_REPO_ROOT="${REPO_ROOT}"
    LEONIDARADIO_ONBOARDING_OUTPUT_DIR="${LEONIDARADIO_ONBOARDING_OUTPUT_ROOT}"
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(leonidaradio_onboarding_tests PRIVATE /W4 /WX /utf-8)
endif()

enable_testing()
set(ONBOARDING_SCENARIOS
    first-start
    external-disappearance
    missing-offline
    stop
    reparse-ancestor
    extended-path
    user-selection
    parallel-submit-query
    bounded-visit)
foreach(scenario IN LISTS ONBOARDING_SCENARIOS)
    add_test(NAME "leonidaradio_onboarding_tests.${scenario}"
             COMMAND leonidaradio_onboarding_tests "${scenario}")
    set_tests_properties("leonidaradio_onboarding_tests.${scenario}" PROPERTIES
        TIMEOUT 120
        SKIP_RETURN_CODE 77
        ENVIRONMENT "LEONIDARADIO_ONBOARDING_SOURCE_DIR=${ONBOARDING_WORKTREE_ROOT};LEONIDARADIO_ONBOARDING_REPO_ROOT=${REPO_ROOT};LEONIDARADIO_ONBOARDING_OUTPUT_DIR=${LEONIDARADIO_ONBOARDING_OUTPUT_ROOT}")
endforeach()
