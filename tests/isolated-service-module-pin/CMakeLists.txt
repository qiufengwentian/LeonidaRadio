cmake_minimum_required(VERSION 3.24)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(LEONIDARADIO_SERVICE_PIN_STANDALONE ON)
    set(CMAKE_POLICY_DEFAULT_CMP0141 NEW CACHE STRING "" FORCE)
else()
    set(LEONIDARADIO_SERVICE_PIN_STANDALONE OFF)
endif()

# These are set before project() in standalone mode so compiler probing also
# uses /Z7 and does not depend on a site-specific PDB manager configuration.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
set(CMAKE_C_FLAGS_DEBUG "/Z7 /Ob0 /Od /RTC1")
set(CMAKE_CXX_FLAGS_DEBUG "/Z7 /Ob0 /Od /RTC1")
set(CMAKE_C_FLAGS_RELEASE "/Z7 /O2 /Ob2 /DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "/Z7 /O2 /Ob2 /DNDEBUG")

if(LEONIDARADIO_SERVICE_PIN_STANDALONE)
    project(leonidaradio_service_module_pin_tests LANGUAGES C CXX)
endif()

get_filename_component(SERVICE_WORKTREE_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

if(NOT TARGET leonidaradio_resources)
    if(LEONIDARADIO_SERVICE_PIN_STANDALONE)
        set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory("${SERVICE_WORKTREE_ROOT}/native/resources"
        leonidaradio_resources)
endif()

add_library(leonidaradio_service_module_pin_fixture SHARED
    service_fixture_dll.cpp
    service_fixture_heap.cpp
    "${SERVICE_WORKTREE_ROOT}/src/runtime/language_resource_service.cpp"
)
target_include_directories(leonidaradio_service_module_pin_fixture PRIVATE
    "${SERVICE_WORKTREE_ROOT}/src"
    "${SERVICE_WORKTREE_ROOT}/native/settings/include"
    "${SERVICE_WORKTREE_ROOT}/native/hud/include"
)
target_compile_features(leonidaradio_service_module_pin_fixture PUBLIC cxx_std_20)
target_compile_definitions(leonidaradio_service_module_pin_fixture PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
)
target_link_libraries(leonidaradio_service_module_pin_fixture PRIVATE
    leonidaradio_resources
    bcrypt
)
if(MSVC)
    target_compile_options(leonidaradio_service_module_pin_fixture PRIVATE
        /W4 /WX /utf-8)
endif()

add_executable(leonidaradio_service_module_pin_tests
    service_module_pin_host.cpp
    service_fixture_heap.cpp
)
target_compile_features(leonidaradio_service_module_pin_tests PRIVATE cxx_std_20)
target_include_directories(leonidaradio_service_module_pin_tests PRIVATE
    "${SERVICE_WORKTREE_ROOT}/native/settings/include"
    "${SERVICE_WORKTREE_ROOT}/native/hud/include"
)
target_compile_definitions(leonidaradio_service_module_pin_tests PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(leonidaradio_service_module_pin_tests PRIVATE
        /W4 /WX /utf-8)
endif()
add_dependencies(leonidaradio_service_module_pin_tests
    leonidaradio_service_module_pin_fixture
)
add_custom_command(TARGET leonidaradio_service_module_pin_tests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:leonidaradio_service_module_pin_fixture>"
        "$<TARGET_FILE_DIR:leonidaradio_service_module_pin_tests>"
)

enable_testing()
add_test(NAME leonidaradio_service_module_pin_tests
         COMMAND leonidaradio_service_module_pin_tests)
set_tests_properties(leonidaradio_service_module_pin_tests PROPERTIES
    TIMEOUT 120
)
