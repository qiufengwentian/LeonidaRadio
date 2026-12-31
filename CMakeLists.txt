cmake_minimum_required(VERSION 3.24)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(POLICY CMP0141)
  cmake_policy(SET CMP0141 NEW)
  set(CMAKE_POLICY_DEFAULT_CMP0141 NEW CACHE STRING "" FORCE)
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
else()
  set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
endif()

project(LeonidaRadio VERSION 0.1.0 LANGUAGES C CXX)
add_library(leonidaradio_plugin_release_source OBJECT
  src/runtime/plugin_release_source.cpp)
target_include_directories(leonidaradio_plugin_release_source PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/native/resources/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/native/hud/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/native/settings/include")
target_link_libraries(leonidaradio_plugin_release_source PUBLIC winhttp)
target_compile_definitions(leonidaradio_plugin_release_source PRIVATE
  NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_compile_features(leonidaradio_plugin_release_source PUBLIC cxx_std_20)
target_compile_options(leonidaradio_plugin_release_source PRIVATE /W4 /WX /utf-8)
add_compile_definitions(LEONIDARADIO_PLUGIN_VERSION="${PROJECT_VERSION}")

if(MSVC AND CMAKE_VERSION VERSION_LESS 3.25)
  foreach(language C CXX)
    foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
      string(APPEND CMAKE_${language}_FLAGS_${config} " /Z7")
    endforeach()
  endforeach()
endif()

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "LeonidaRadio targets Windows x64 only")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LEONIDARADIO_VICEHOOK_SDK "" CACHE PATH "ViceHook SDK directory containing inc/ and lib/")
if(NOT LEONIDARADIO_VICEHOOK_SDK)
  foreach(candidate
      "${CMAKE_SOURCE_DIR}/.tmp/vicehook-v0.33.0/SDK"
      "${CMAKE_SOURCE_DIR}/../../.tmp/vicehook-v0.33.0/SDK"
      "${CMAKE_SOURCE_DIR}/../.tmp/vicehook-v0.33.0/SDK"
      "${CMAKE_SOURCE_DIR}/.tmp/vicehook-v0.32.0/SDK"
      "${CMAKE_SOURCE_DIR}/../../.tmp/vicehook-v0.32.0/SDK"
      "${CMAKE_SOURCE_DIR}/../.tmp/vicehook-v0.32.0/SDK"
      "${CMAKE_SOURCE_DIR}/.tmp/vicehook/SDK"
      "${CMAKE_SOURCE_DIR}/../../.tmp/vicehook/SDK"
      "${CMAKE_SOURCE_DIR}/../.tmp/vicehook/SDK"
      )
    if(EXISTS "${candidate}/inc/main.h" AND EXISTS "${candidate}/lib/ViceHook.lib")
      set(LEONIDARADIO_VICEHOOK_SDK "${candidate}" CACHE PATH "ViceHook SDK directory containing inc/ and lib/" FORCE)
      break()
    endif()
  endforeach()
endif()

if(NOT EXISTS "${LEONIDARADIO_VICEHOOK_SDK}/inc/main.h" OR NOT EXISTS "${LEONIDARADIO_VICEHOOK_SDK}/lib/ViceHook.lib")
  message(FATAL_ERROR
    "ViceHook SDK 0.33.0, 0.32.0 or 0.31.0 was not found. Pass -DLEONIDARADIO_VICEHOOK_SDK=<path to the SDK folder from the official release>.")
endif()

add_library(LeonidaRadio SHARED
  src/asi_entry.cpp
  native/settings/settings.rc
  src/runtime/hud_owner.cpp
  src/runtime/hud_presentation_coordinator.cpp
  src/runtime/language_resource_service.cpp
  src/runtime/lifecycle_log.cpp
  src/runtime/runtime_diagnostics_sampler.cpp
  src/runtime/supported_resource_identity.cpp
  src/platform/environment_capabilities.cpp
  src/platform/hook_version.cpp
  src/platform/monotonic_clock.cpp
  src/runtime/plugin_runtime.cpp)
# 资源脚本按仓库根解析相对路径，图标路径不依赖构建目录或 include 目录深度。
set_source_files_properties(native/settings/settings.rc PROPERTIES
  INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/native/hud/CMakeLists.txt")
  add_subdirectory(native/hud)
endif()
set_target_properties(LeonidaRadio PROPERTIES SUFFIX ".asi")
target_include_directories(LeonidaRadio PRIVATE
  "${LEONIDARADIO_VICEHOOK_SDK}/inc"
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(LeonidaRadio PRIVATE "${LEONIDARADIO_VICEHOOK_SDK}/lib/ViceHook.lib")
target_include_directories(LeonidaRadio PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/native/settings/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/native/timeline/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/native/resources/include")
include(CTest)
add_subdirectory(native/resources)
add_subdirectory(native/timeline)
add_subdirectory(native/radio)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/native/settings/CMakeLists.txt")
  add_subdirectory(native/settings)
endif()
target_link_libraries(LeonidaRadio PRIVATE
  leonidaradio_radio
  leonidaradio_resources
  leonidaradio_hud
  leonidaradio_timeline
  leonidaradio_settings
  leonidaradio_plugin_release_source)
target_compile_definitions(LeonidaRadio PRIVATE
  NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
  LEONIDARADIO_PLUGIN_VERSION="${PROJECT_VERSION}")
target_compile_options(LeonidaRadio PRIVATE /W4 /WX /utf-8)

if(BUILD_TESTING)
  add_executable(leonidaradio_plugin_release_source_tests
    tests/plugin_release_source_tests.cpp
    $<TARGET_OBJECTS:leonidaradio_plugin_release_source>)
  target_include_directories(leonidaradio_plugin_release_source_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/native/settings/include")
  target_link_libraries(leonidaradio_plugin_release_source_tests PRIVATE
    leonidaradio_plugin_release_source leonidaradio_settings)
  target_compile_definitions(leonidaradio_plugin_release_source_tests PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_compile_options(leonidaradio_plugin_release_source_tests PRIVATE /W4 /WX /utf-8)
  add_test(NAME LeonidaRadio.PluginReleaseSource
    COMMAND leonidaradio_plugin_release_source_tests)
  set_tests_properties(LeonidaRadio.PluginReleaseSource PROPERTIES
    ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR};LEONIDARADIO_TEST_OUTPUT_DIR=${CMAKE_BINARY_DIR}/plugin-release-source-output"
    RESOURCE_LOCK [[Local\LeonidaRadio.AgentDesktopTests]]
    TIMEOUT 30)

  add_executable(leonidaradio_runtime_diagnostics_sampler_tests
    tests/runtime_diagnostics_sampler_tests.cpp
    src/runtime/runtime_diagnostics_sampler.cpp
    src/platform/hook_version.cpp)
  target_include_directories(leonidaradio_runtime_diagnostics_sampler_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/native/settings/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/native/hud/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/native/timeline/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/native/resources/include")
  target_compile_definitions(leonidaradio_runtime_diagnostics_sampler_tests PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_compile_options(leonidaradio_runtime_diagnostics_sampler_tests PRIVATE
    /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_runtime_diagnostics_sampler_tests PRIVATE
    leonidaradio_settings)
  add_test(NAME LeonidaRadio.RuntimeDiagnosticsSampler
    COMMAND leonidaradio_runtime_diagnostics_sampler_tests)
  set_tests_properties(LeonidaRadio.RuntimeDiagnosticsSampler PROPERTIES
    RESOURCE_LOCK [[Local\LeonidaRadio.AgentDesktopTests]]
    TIMEOUT 30)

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

  if(TARGET LeonidaRadioAutoProbeCaptionPreview)
    add_executable(leonidaradio_radio_auto_probe_caption_lifecycle_tests
      native/radio/tests/radio_auto_probe_caption_lifecycle_tests.cpp)
    set_target_properties(leonidaradio_radio_auto_probe_caption_lifecycle_tests PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
    target_include_directories(leonidaradio_radio_auto_probe_caption_lifecycle_tests
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_definitions(leonidaradio_radio_auto_probe_caption_lifecycle_tests PRIVATE
      NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
      LEONIDARADIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(leonidaradio_radio_auto_probe_caption_lifecycle_tests
      PRIVATE /W4 /WX /utf-8)
    target_link_libraries(leonidaradio_radio_auto_probe_caption_lifecycle_tests
      PRIVATE fake_vicehook user32)
    add_dependencies(leonidaradio_radio_auto_probe_caption_lifecycle_tests
      LeonidaRadioAutoProbeCaptionPreview fake_vicehook)
    add_test(NAME leonidaradio_radio_auto_probe_caption_lifecycle_tests
      COMMAND "$<TARGET_FILE:leonidaradio_radio_auto_probe_caption_lifecycle_tests>"
        "$<TARGET_FILE:LeonidaRadioAutoProbeCaptionPreview>"
        "${CMAKE_BINARY_DIR}/test-output")
    set_tests_properties(leonidaradio_radio_auto_probe_caption_lifecycle_tests PROPERTIES
      TIMEOUT 30
      SKIP_RETURN_CODE 77
      RESOURCE_LOCK [[Local\LeonidaRadio.AgentDesktopTests]]
      ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:fake_vicehook>")
  endif()

  add_executable(leonidaradio_lifecycle_tests
    tests/lifecycle_tests.cpp)
  set_target_properties(leonidaradio_lifecycle_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
  target_include_directories(leonidaradio_lifecycle_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_compile_definitions(leonidaradio_lifecycle_tests PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_compile_options(leonidaradio_lifecycle_tests PRIVATE /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_lifecycle_tests PRIVATE fake_vicehook dwmapi user32)
  add_dependencies(leonidaradio_lifecycle_tests LeonidaRadio fake_vicehook)

  foreach(scenario
      initialize
      hud-lifecycle
      hud-owner-sync-failure
      shared-presentation-fail-closed
      hud-lifecycle-installed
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
    if(scenario STREQUAL "hud-lifecycle-installed")
      add_test(
        NAME "LeonidaRadio.Lifecycle.${scenario}"
        COMMAND "$<TARGET_FILE:leonidaradio_lifecycle_tests>"
          "${scenario}" "$<TARGET_FILE:LeonidaRadio>")
      set_tests_properties("LeonidaRadio.Lifecycle.${scenario}" PROPERTIES
        TIMEOUT 30
        SKIP_RETURN_CODE 77
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        ENVIRONMENT_MODIFICATION
          "PATH=path_list_prepend:$<TARGET_FILE_DIR:fake_vicehook>")
    else()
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
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        ENVIRONMENT_MODIFICATION
          "PATH=path_list_prepend:$<TARGET_FILE_DIR:fake_vicehook>")
    endif()
  endforeach()

  add_executable(leonidaradio_hud_owner_tests
    tests/hud_owner_tests.cpp
    src/runtime/hud_owner.cpp)
  set_target_properties(leonidaradio_hud_owner_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
  target_include_directories(leonidaradio_hud_owner_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_compile_definitions(leonidaradio_hud_owner_tests PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_compile_options(leonidaradio_hud_owner_tests PRIVATE /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_hud_owner_tests PRIVATE
    leonidaradio_hud dwmapi)
  foreach(hud_owner_scenario
      early-stop-before-overlay
      overlay-event-failure
      font-initialization-failure
      diagnostics-do-not-deadlock
      slow-worker-exit
      late-external-overlay-reference)
    add_test(
      NAME "LeonidaRadio.HudOwner.${hud_owner_scenario}"
      COMMAND "$<TARGET_FILE:leonidaradio_hud_owner_tests>" "${hud_owner_scenario}")
    set_tests_properties("LeonidaRadio.HudOwner.${hud_owner_scenario}" PROPERTIES
      TIMEOUT 30
      SKIP_RETURN_CODE 77
      ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}")
  endforeach()
  set_tests_properties(
    "LeonidaRadio.HudOwner.font-initialization-failure"
    "LeonidaRadio.HudOwner.slow-worker-exit"
    "LeonidaRadio.HudOwner.late-external-overlay-reference"
    PROPERTIES RESOURCE_LOCK "hud-owner-installed-font")

  add_library(leonidaradio_coordinator_fixture_dll SHARED
    tests/coordinator_fixture_dll.cpp
    src/runtime/hud_presentation_coordinator.cpp
    src/runtime/language_resource_service.cpp
    src/runtime/supported_resource_identity.cpp)
  set_target_properties(leonidaradio_coordinator_fixture_dll PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
  target_include_directories(leonidaradio_coordinator_fixture_dll PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_compile_definitions(leonidaradio_coordinator_fixture_dll PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_compile_options(leonidaradio_coordinator_fixture_dll PRIVATE
    /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_coordinator_fixture_dll PRIVATE
    leonidaradio_settings leonidaradio_timeline leonidaradio_hud leonidaradio_resources
    leonidaradio_plugin_release_source)

  add_executable(leonidaradio_hud_presentation_coordinator_tests
    tests/hud_presentation_coordinator_tests.cpp
    src/runtime/hud_presentation_coordinator.cpp
    src/runtime/language_resource_service.cpp
    src/runtime/supported_resource_identity.cpp)
  set_target_properties(leonidaradio_hud_presentation_coordinator_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
  target_include_directories(leonidaradio_hud_presentation_coordinator_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_compile_definitions(leonidaradio_hud_presentation_coordinator_tests PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_compile_options(leonidaradio_hud_presentation_coordinator_tests PRIVATE
    /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_hud_presentation_coordinator_tests PRIVATE
    leonidaradio_settings leonidaradio_timeline leonidaradio_hud leonidaradio_resources
    leonidaradio_plugin_release_source)
  add_dependencies(leonidaradio_hud_presentation_coordinator_tests
    LeonidaRadio leonidaradio_coordinator_fixture_dll)
  foreach(coordinator_scenario
      initial-loaded-settings
      initial-apply-rejected
      stale-scene-observation
      settings-transaction-retry
      controller-retry-after-failure
      late-port-release
      late-port-module-pin
      port-teardown-unload
      port-settings-teardown-unload
      port-copy-pin-retain-failure
      slow-settings-stop
      timeline-runtime-port
      timeline-cue-settings-lifetime
      caption-policy-startup-loaded
      caption-policy-future-cues
      caption-policy-bottom-bilingual
      caption-policy-police-channel
      channel-language-resolution
      locale-caption-query-switch
      controller-locale-refresh
      start-failure-cleanup
      timeline-query-port-pin-order
      preferred-locale
      resource-guidance-semantics)
    add_test(
      NAME "LeonidaRadio.Coordinator.${coordinator_scenario}"
      COMMAND "$<TARGET_FILE:leonidaradio_hud_presentation_coordinator_tests>"
        "${coordinator_scenario}"
        "$<TARGET_FILE:leonidaradio_coordinator_fixture_dll>")
    set_tests_properties("LeonidaRadio.Coordinator.${coordinator_scenario}" PROPERTIES
      TIMEOUT 60
      SKIP_RETURN_CODE 77
      RESOURCE_LOCK "hud-owner-installed-font"
      ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}")
  endforeach()

  add_executable(leonidaradio_onboarding_discovery_tests
    tests/onboarding/onboarding_tests.cpp
    src/runtime/language_resource_service.cpp
    src/runtime/supported_resource_identity.cpp)
  set_target_properties(leonidaradio_onboarding_discovery_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
  target_include_directories(leonidaradio_onboarding_discovery_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime")
  target_compile_definitions(leonidaradio_onboarding_discovery_tests PRIVATE
    LEONIDARADIO_ONBOARDING_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    LEONIDARADIO_ONBOARDING_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
    LEONIDARADIO_ONBOARDING_OUTPUT_DIR="${CMAKE_BINARY_DIR}/onboarding-output"
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_compile_options(leonidaradio_onboarding_discovery_tests PRIVATE
    /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_onboarding_discovery_tests PRIVATE
    leonidaradio_settings leonidaradio_resources)
  foreach(onboarding_scenario
      first-start
      external-disappearance
      missing-offline
      stop
      reparse-ancestor
      extended-path
      user-selection
      parallel-submit-query
      bounded-visit)
    add_test(
      NAME "LeonidaRadio.Onboarding.${onboarding_scenario}"
      COMMAND "$<TARGET_FILE:leonidaradio_onboarding_discovery_tests>"
        "${onboarding_scenario}")
    set_tests_properties("LeonidaRadio.Onboarding.${onboarding_scenario}" PROPERTIES
      TIMEOUT 120
      SKIP_RETURN_CODE 77)
  endforeach()

  if(NOT DEFINED LEONIDARADIO_PRODUCTION_OFFICIAL_ROOT)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.tmp/upstream-v1.4.2-check/index.json")
      set(LEONIDARADIO_PRODUCTION_OFFICIAL_ROOT
        "${CMAKE_CURRENT_SOURCE_DIR}/.tmp")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../.tmp/upstream-v1.4.2-check/index.json")
      set(LEONIDARADIO_PRODUCTION_OFFICIAL_ROOT
        "${CMAKE_CURRENT_SOURCE_DIR}/../../.tmp")
    else()
      set(LEONIDARADIO_PRODUCTION_OFFICIAL_ROOT
        "${CMAKE_CURRENT_SOURCE_DIR}/.tmp")
    endif()
  endif()
  if(NOT DEFINED LEONIDARADIO_PRODUCTION_TEMP_ROOT OR
     "${LEONIDARADIO_PRODUCTION_TEMP_ROOT}" STREQUAL "")
    set(LEONIDARADIO_PRODUCTION_TEMP_ROOT
      "${CMAKE_BINARY_DIR}/production-temp")
  endif()

  add_executable(leonidaradio_production_resource_wiring_tests
    tests/production_resource_wiring_tests.cpp
    src/runtime/hud_presentation_coordinator.cpp
    src/runtime/language_resource_service.cpp
    src/runtime/supported_resource_identity.cpp)
  set_target_properties(leonidaradio_production_resource_wiring_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
  target_include_directories(leonidaradio_production_resource_wiring_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_compile_definitions(leonidaradio_production_resource_wiring_tests PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_compile_options(leonidaradio_production_resource_wiring_tests PRIVATE /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_production_resource_wiring_tests PRIVATE
    leonidaradio_settings leonidaradio_timeline leonidaradio_hud leonidaradio_resources
    leonidaradio_plugin_release_source ws2_32)
  add_dependencies(leonidaradio_production_resource_wiring_tests
    LeonidaRadio leonidaradio_coordinator_fixture_dll)
  # CTest ENVIRONMENT 字符串按 CMake 转义解析，Windows 反斜杠路径会触发
  # "Invalid character escape"，统一转成正斜杠。
  string(REPLACE "\\" "/" production_repo_root
    "${CMAKE_CURRENT_SOURCE_DIR}")
  string(REPLACE "\\" "/" production_official_root
    "${LEONIDARADIO_PRODUCTION_OFFICIAL_ROOT}")
  string(REPLACE "\\" "/" production_temp_root
    "${LEONIDARADIO_PRODUCTION_TEMP_ROOT}")
  foreach(production_scenario
      empty-requests
      real-directory
      real-zip
      partial-coverage
      import-failure-keeps-old
      nonblocking-stop
      real-seam
      port-fail-closed
      i52-combined
      i52-retry-restart)
    add_test(
      NAME "LeonidaRadio.ProductionResourceWiring.${production_scenario}"
      COMMAND "$<TARGET_FILE:leonidaradio_production_resource_wiring_tests>"
        "${production_scenario}"
        "$<TARGET_FILE:leonidaradio_coordinator_fixture_dll>")
    if(production_scenario STREQUAL "real-zip" OR
       production_scenario STREQUAL "nonblocking-stop" OR
       production_scenario STREQUAL "i52-retry-restart")
      set(production_timeout 900)
    else()
      set(production_timeout 240)
    endif()
    set_tests_properties("LeonidaRadio.ProductionResourceWiring.${production_scenario}" PROPERTIES
      TIMEOUT ${production_timeout}
      SKIP_RETURN_CODE 77
      RESOURCE_LOCK [[Local\LeonidaRadio.AgentDesktopTests]]
      ENVIRONMENT
        "LEONIDARADIO_PRODUCTION_REPO_ROOT=${production_repo_root};LEONIDARADIO_PRODUCTION_OFFICIAL_ROOT=${production_official_root};LEONIDARADIO_PRODUCTION_TEMP_ROOT=${production_temp_root};LEONIDARADIO_PRODUCTION_REAL_DIRECTORY=${production_official_root}/upstream-v1.4.2-bundle-check/allowed/zh-Hans;LEONIDARADIO_PRODUCTION_REAL_ZIP=${production_official_root}/upstream-v1.4.2-bundle-check/pack.zh-Hans.zip;LEONIDARADIO_PRODUCTION_REAL_INDEX=${production_official_root}/upstream-v1.4.2-check/index.json")
  endforeach()

  # #15 组合纵切：真实设置窗口 → 真实资源服务 → 受控发行源。
  # 这条路径不伪造“已下载”：发行索引与完整包都真的从本机 loopback HTTP
  # 服务取回，资源服务真的校验、安装、关联并启用语言包，设置窗口真的
  # 用点击驱动整条链路。
  add_executable(leonidaradio_online_selection_wiring_tests
    tests/online_selection_wiring_tests.cpp
    src/runtime/language_resource_service.cpp)
  set_target_properties(leonidaradio_online_selection_wiring_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
  target_include_directories(leonidaradio_online_selection_wiring_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
  # 组合测试的产物根编译期绑定在本构建目录内，随构建隔离，不再指向固定系统根。
  string(REPLACE "\\" "/" online_selection_output_root
    "${CMAKE_BINARY_DIR}/.tmp/online-selection-output")
  target_compile_definitions(leonidaradio_online_selection_wiring_tests PRIVATE
    LEONIDARADIO_ONLINE_SELECTION_OUTPUT_DIR="${online_selection_output_root}"
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
  target_compile_options(leonidaradio_online_selection_wiring_tests PRIVATE /W4 /WX /utf-8)
  target_link_libraries(leonidaradio_online_selection_wiring_tests PRIVATE
    leonidaradio_settings leonidaradio_timeline leonidaradio_hud leonidaradio_resources ws2_32)
  string(REPLACE "\\" "/" online_selection_source_root
    "${CMAKE_CURRENT_SOURCE_DIR}")
  foreach(online_selection_scenario guidance-selection rejected-request)
    add_test(
      NAME "LeonidaRadio.OnlineSelectionWiring.${online_selection_scenario}"
      COMMAND "$<TARGET_FILE:leonidaradio_online_selection_wiring_tests>"
        "${online_selection_scenario}")
    # 产物根随构建隔离，两个场景只清理各自的子目录；同名资源锁继续串行化。
    set_tests_properties("LeonidaRadio.OnlineSelectionWiring.${online_selection_scenario}" PROPERTIES
      TIMEOUT 300
      SKIP_RETURN_CODE 77
      RESOURCE_LOCK [[Local\LeonidaRadio.AgentDesktopTests]]
      ENVIRONMENT
        "LEONIDARADIO_ONLINE_SELECTION_SOURCE_DIR=${online_selection_source_root}")
  endforeach()

  add_test(NAME LeonidaRadio.Lifecycle.missing-host
    COMMAND "${CMAKE_COMMAND}"
      "-DTEST_EXECUTABLE=$<TARGET_FILE:leonidaradio_lifecycle_tests>"
      "-DPLUGIN=$<TARGET_FILE:LeonidaRadio>"
      "-DTEST_DIRECTORY=${CMAKE_BINARY_DIR}/tests/missing-host/$<CONFIG>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/lifecycle_launcher_tests.cmake")
  set_tests_properties(LeonidaRadio.Lifecycle.missing-host PROPERTIES TIMEOUT 30)

  function(add_capability_host target)
    add_library(${target} SHARED tests/fake_capability_host.cpp)
    set_target_properties(${target} PROPERTIES
      OUTPUT_NAME "ViceHook"
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/${target}/$<CONFIG>"
      ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/${target}/lib/$<CONFIG>")
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
    if(target STREQUAL "capability_host_legacy")
      target_compile_definitions(${target} PRIVATE CAPABILITY_HOST_LEGACY)
    endif()
  endfunction()

  function(add_capability_tests target host)
    add_executable(${target} tests/capability_tests.cpp)
    set_target_properties(${target} PROPERTIES
      OUTPUT_NAME "leonidaradio_capability_tests"
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/${host}/$<CONFIG>")
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
    target_link_libraries(${target} PRIVATE ${host})
    add_dependencies(${target} ${host} LeonidaRadio)
  endfunction()

  add_capability_host(capability_host_modern)
  add_capability_host(capability_host_legacy)
  add_capability_tests(leonidaradio_capability_tests_modern capability_host_modern)
  add_capability_tests(leonidaradio_capability_tests_legacy capability_host_legacy)

  foreach(scenario
      modern-known
      missing-feature
      pedestrian-geometry-missing
      partial-pedestrian-geometry
      host-text-truncation
      unknown-build
      unverified-build
      future-compatible
      feature-query-unknown
      delayed-feature-appears
      capability-loss-and-recovery
      pending-to-available
      pending-not-converted-by-other-feature
      pending-capability-never-appears
      independent-capability-isolation
      unsupported-layer
      unknown-layer
      old-hook
      reload-diagnostic-once
      reload-wait-reports-timeout
      host-io-failure-isolated
      stability-isolated
      radio-provider-selection-and-switch)
    add_test(
      NAME "LeonidaRadio.Capability.${scenario}"
      COMMAND $<TARGET_FILE:leonidaradio_capability_tests_modern> "${scenario}" $<TARGET_FILE:LeonidaRadio>)
    set_tests_properties("LeonidaRadio.Capability.${scenario}" PROPERTIES TIMEOUT 30)
  endforeach()
  add_test(
    NAME "LeonidaRadio.Capability.legacy-031"
    COMMAND $<TARGET_FILE:leonidaradio_capability_tests_legacy> "legacy-031" $<TARGET_FILE:LeonidaRadio>)
  set_tests_properties("LeonidaRadio.Capability.legacy-031" PROPERTIES TIMEOUT 30)

  add_subdirectory(tests/isolated-service-module-pin)
  add_subdirectory(tests/download)
endif()

# The standalone packaging project owns its build directory and manifest checks.
# Register a root target that configures and builds it against the ASI from
# this same build tree, after the production library has been linked.
set(LEONIDARADIO_PACKAGE_BUILD_DIR "${CMAKE_BINARY_DIR}/packaging")
if(DEFINED ENV{LEONIDARADIO_PACKAGE_PYTHON} AND NOT "$ENV{LEONIDARADIO_PACKAGE_PYTHON}" STREQUAL "")
  set(LEONIDARADIO_ROOT_PACKAGE_PYTHON "-DLEONIDARADIO_PACKAGE_PYTHON=$ENV{LEONIDARADIO_PACKAGE_PYTHON}")
endif()
set(LEONIDARADIO_ROOT_PACKAGE_ARGS
  -S "${CMAKE_CURRENT_SOURCE_DIR}/packaging"
  -B "${LEONIDARADIO_PACKAGE_BUILD_DIR}"
  -G "${CMAKE_GENERATOR}"
  -DCMAKE_BUILD_TYPE=Release
  -DBUILD_TESTING=OFF
  "${LEONIDARADIO_ROOT_PACKAGE_PYTHON}")
if(CMAKE_GENERATOR_PLATFORM)
  list(APPEND LEONIDARADIO_ROOT_PACKAGE_ARGS -A "${CMAKE_GENERATOR_PLATFORM}")
endif()
if(CMAKE_GENERATOR_TOOLSET)
  list(APPEND LEONIDARADIO_ROOT_PACKAGE_ARGS -T "${CMAKE_GENERATOR_TOOLSET}")
endif()
if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_MAKE_PROGRAM)
  list(APPEND LEONIDARADIO_ROOT_PACKAGE_ARGS "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
endif()
if(CMAKE_CONFIGURATION_TYPES)
  set(LEONIDARADIO_ROOT_MULTI_CONFIG 1)
else()
  set(LEONIDARADIO_ROOT_MULTI_CONFIG 0)
endif()
add_custom_target(package
  COMMAND "${CMAKE_COMMAND}"
    "-DROOT_CONFIG=$<CONFIG>"
    "-DROOT_BUILD_DIR=${CMAKE_BINARY_DIR}"
    "-DROOT_MULTI_CONFIG=${LEONIDARADIO_ROOT_MULTI_CONFIG}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/packaging/require_release_package.cmake"
  COMMAND "${CMAKE_COMMAND}" ${LEONIDARADIO_ROOT_PACKAGE_ARGS}
    "-DLEONIDARADIO_PRODUCTION_ASI=$<TARGET_FILE:LeonidaRadio>"
  COMMAND "${CMAKE_COMMAND}" --build "${LEONIDARADIO_PACKAGE_BUILD_DIR}" --config Release --target package
  DEPENDS LeonidaRadio
  COMMENT "Packaging LeonidaRadio from this clean build"
  VERBATIM)
