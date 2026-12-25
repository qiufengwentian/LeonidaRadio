cmake_minimum_required(VERSION 3.24)

set(CMAKE_POLICY_DEFAULT_CMP0141 NEW)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded CACHE STRING "Use embedded debug information with this MSVC toolchain" FORCE)
set(CMAKE_CXX_FLAGS_DEBUG "/Z7 /Ob0 /Od /RTC1" CACHE STRING "Debug flags for this MSVC toolchain" FORCE)

project(LeonidaRadio VERSION 0.1.0 LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "LeonidaRadio targets Windows x64 only")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(LEONIDARADIO_VICEHOOK_SDK "" CACHE PATH "ViceHook SDK directory containing inc/ and lib/")
if(NOT LEONIDARADIO_VICEHOOK_SDK)
  foreach(candidate
      "${CMAKE_SOURCE_DIR}/.tmp/vicehook/SDK"
      "${CMAKE_SOURCE_DIR}/../../.tmp/vicehook/SDK"
      "${CMAKE_SOURCE_DIR}/../.tmp/vicehook/SDK")
    if(EXISTS "${candidate}/inc/main.h" AND EXISTS "${candidate}/lib/ViceHook.lib")
      set(LEONIDARADIO_VICEHOOK_SDK "${candidate}" CACHE PATH "ViceHook SDK directory containing inc/ and lib/" FORCE)
      break()
    endif()
  endforeach()
endif()

if(NOT EXISTS "${LEONIDARADIO_VICEHOOK_SDK}/inc/main.h" OR NOT EXISTS "${LEONIDARADIO_VICEHOOK_SDK}/lib/ViceHook.lib")
  message(FATAL_ERROR
    "ViceHook SDK 0.31.0 or newer was not found. Pass -DLEONIDARADIO_VICEHOOK_SDK=<path to the SDK folder from the official release>.")
endif()

add_library(LeonidaRadio SHARED
  src/asi_entry.cpp
  src/runtime/lifecycle_log.cpp
  src/runtime/plugin_runtime.cpp)
set_target_properties(LeonidaRadio PROPERTIES SUFFIX ".asi")
target_include_directories(LeonidaRadio PRIVATE
  "${LEONIDARADIO_VICEHOOK_SDK}/inc"
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(LeonidaRadio PRIVATE "${LEONIDARADIO_VICEHOOK_SDK}/lib/ViceHook.lib")
target_compile_definitions(LeonidaRadio PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(LeonidaRadio PRIVATE /W4 /WX /utf-8)

include(CTest)
add_subdirectory(native/resources)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/native/hud/CMakeLists.txt")
  add_subdirectory(native/hud)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/native/settings/CMakeLists.txt")
  add_subdirectory(native/settings)
endif()

if(BUILD_TESTING)
  add_library(fake_vicehook SHARED
    tests/fake_vicehook.cpp)
  set_target_properties(fake_vicehook PROPERTIES
    OUTPUT_NAME "ViceHook"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/lib/$<CONFIG>")
  target_include_directories(fake_vicehook PRIVATE
    "${LEONIDARADIO_VICEHOOK_SDK}/inc"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_compile_definitions(fake_vicehook PRIVATE
    VICEHOOK_BUILDING NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_compile_options(fake_vicehook PRIVATE /W4 /WX /utf-8)

  add_executable(leonidaradio_lifecycle_tests
    tests/lifecycle_tests.cpp)
  set_target_properties(leonidaradio_lifecycle_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
  target_include_directories(leonidaradio_lifecycle_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_compile_definitions(leonidaradio_lifecycle_tests PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_compile_options(leonidaradio_lifecycle_tests PRIVATE /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_lifecycle_tests PRIVATE fake_vicehook)
  add_dependencies(leonidaradio_lifecycle_tests LeonidaRadio fake_vicehook)

  foreach(scenario
      initialize
      duplicate-start
      duplicate-load
      unload-before-first-tick
      initialization-failure
      worker-start-failure
      reload-with-blocked-host-log
      bounded-reload-log
      reload-resource-cleanup
      log-contention
      instance-mutex-init-retry
      instance-mutex-reload-retry
      instance-mutex-budget-exhausted
      future-hook-version
      released-hook-version
      unsupported-hook-version
      process-exit
      process-exit-during-reload)
    add_test(
      NAME "LeonidaRadio.Lifecycle.${scenario}"
      COMMAND "${CMAKE_COMMAND}"
        "-DTEST_EXECUTABLE=$<TARGET_FILE:leonidaradio_lifecycle_tests>"
        "-DVICEHOOK_DLL=$<TARGET_FILE:fake_vicehook>"
        "-DPLUGIN=$<TARGET_FILE:LeonidaRadio>"
        "-DSCENARIO=${scenario}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_lifecycle.cmake")
    set_tests_properties("LeonidaRadio.Lifecycle.${scenario}" PROPERTIES
      TIMEOUT 30
      ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:fake_vicehook>")
  endforeach()

  add_test(NAME LeonidaRadio.Lifecycle.missing-host
    COMMAND "${CMAKE_COMMAND}"
      "-DTEST_EXECUTABLE=$<TARGET_FILE:leonidaradio_lifecycle_tests>"
      "-DPLUGIN=$<TARGET_FILE:LeonidaRadio>"
      "-DTEST_DIRECTORY=${CMAKE_BINARY_DIR}/tests/missing-host/$<CONFIG>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/lifecycle_launcher_tests.cmake")
  set_tests_properties(LeonidaRadio.Lifecycle.missing-host PROPERTIES TIMEOUT 30)
endif()
