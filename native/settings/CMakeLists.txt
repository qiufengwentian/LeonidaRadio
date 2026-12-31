cmake_minimum_required(VERSION 3.24)

project(leonidaradio_settings LANGUAGES CXX)

add_library(leonidaradio_settings STATIC
    src/settings_core.cpp
    src/settings_store.cpp
    src/ui_language.cpp
    src/settings_ui.cpp
    src/diagnostics_snapshot.cpp
    src/diagnostics_ui_text.cpp)
target_include_directories(leonidaradio_settings PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(leonidaradio_settings PUBLIC cxx_std_20)
if(WIN32)
    target_link_libraries(leonidaradio_settings PUBLIC
        leonidaradio_hud d2d1 dwrite dwmapi windowscodecs ole32 shell32)
    target_compile_definitions(leonidaradio_settings PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_settings PRIVATE /W4 /WX /utf-8)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(leonidaradio_settings_runtime_tests
        tests/settings_runtime_tests.cpp)
    target_link_libraries(leonidaradio_settings_runtime_tests PRIVATE
        leonidaradio_settings leonidaradio_hud)
    target_compile_definitions(leonidaradio_settings_runtime_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_settings_runtime_tests PRIVATE /W4 /WX /utf-8)

    add_library(leonidaradio_settings_plugin_pin_dll SHARED
        tests/plugin_update_module_pin_dll.cpp)
    target_link_libraries(leonidaradio_settings_plugin_pin_dll PRIVATE
        leonidaradio_settings leonidaradio_hud)
    target_compile_features(leonidaradio_settings_plugin_pin_dll PRIVATE cxx_std_20)
    target_compile_definitions(leonidaradio_settings_plugin_pin_dll PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_settings_plugin_pin_dll PRIVATE /W4 /WX /utf-8)
    add_dependencies(leonidaradio_settings_runtime_tests
        leonidaradio_settings_plugin_pin_dll)

    add_executable(leonidaradio_settings_ui_tests
        tests/settings_ui_tests.cpp)
    target_link_libraries(leonidaradio_settings_ui_tests PRIVATE
        leonidaradio_settings leonidaradio_hud)
    target_compile_definitions(leonidaradio_settings_ui_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_settings_ui_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME "LeonidaRadio.Settings.UiFeedbackAndPreview"
        COMMAND leonidaradio_settings_ui_tests)
    set_tests_properties("LeonidaRadio.Settings.UiFeedbackAndPreview" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../..;LEONIDARADIO_TEST_OUTPUT_DIR=${CMAKE_BINARY_DIR}/settings-ui-output"
        TIMEOUT 120)
    add_executable(leonidaradio_settings_i18n_tests
        tests/settings_i18n_tests.cpp)
    target_link_libraries(leonidaradio_settings_i18n_tests PRIVATE
        leonidaradio_settings leonidaradio_hud)
    target_compile_definitions(leonidaradio_settings_i18n_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_settings_i18n_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME "LeonidaRadio.Settings.UiLanguageDetection"
        COMMAND leonidaradio_settings_i18n_tests)
    set_tests_properties("LeonidaRadio.Settings.UiLanguageDetection" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../..;LEONIDARADIO_TEST_OUTPUT_DIR=${CMAKE_BINARY_DIR}/settings-i18n-output"
        TIMEOUT 120)
    add_executable(leonidaradio_settings_diagnostics_tests
        tests/settings_diagnostics_tests.cpp)
    target_link_libraries(leonidaradio_settings_diagnostics_tests PRIVATE
        leonidaradio_settings leonidaradio_hud)
    target_compile_definitions(leonidaradio_settings_diagnostics_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_settings_diagnostics_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME "LeonidaRadio.Settings.Diagnostics"
        COMMAND leonidaradio_settings_diagnostics_tests)
    set_tests_properties("LeonidaRadio.Settings.Diagnostics" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../..;LEONIDARADIO_TEST_OUTPUT_DIR=${CMAKE_BINARY_DIR}/settings-diagnostics-output"
        TIMEOUT 120)
    add_executable(leonidaradio_settings_resource_tests
        tests/settings_resource_tests.cpp)
    target_link_libraries(leonidaradio_settings_resource_tests PRIVATE
        leonidaradio_settings leonidaradio_hud)
    target_compile_definitions(leonidaradio_settings_resource_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_settings_resource_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME "LeonidaRadio.Settings.ResourceService"
        COMMAND leonidaradio_settings_resource_tests)
    set_tests_properties("LeonidaRadio.Settings.ResourceService" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../..;LEONIDARADIO_TEST_OUTPUT_DIR=${CMAKE_BINARY_DIR}/settings-resource-output"
        TIMEOUT 120)
    set(LEONIDARADIO_SETTINGS_SCENARIOS
        defaults
        caption-policy
        caption-policy-ui
        channel-languages
        persistence
        hotkey
        hotkey-rebind
        hotkey-capture-ui
        captions
        port
        language
        resetall
        lifecycle
        transparent
        focus
        preview
        retry
        concurrent
        startup-cancel
        allocation-failure
        port-restart
        stop-race)
    foreach(scenario IN LISTS LEONIDARADIO_SETTINGS_SCENARIOS)
        add_test(NAME "LeonidaRadio.Settings.${scenario}"
            COMMAND leonidaradio_settings_runtime_tests "${scenario}")
        set_tests_properties("LeonidaRadio.Settings.${scenario}" PROPERTIES
            ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
            TIMEOUT 120
            SKIP_RETURN_CODE 77)
    endforeach()
    add_test(NAME "LeonidaRadio.Settings.plugin-update"
        COMMAND leonidaradio_settings_runtime_tests "plugin-update")
    set_tests_properties("LeonidaRadio.Settings.plugin-update" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        TIMEOUT 120)
    add_test(NAME "LeonidaRadio.Settings.plugin-update-states"
        COMMAND leonidaradio_settings_runtime_tests "plugin-update-states")
    set_tests_properties("LeonidaRadio.Settings.plugin-update-states" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        TIMEOUT 120)
    add_test(NAME "LeonidaRadio.Settings.plugin-update-worker-lifecycle"
        COMMAND leonidaradio_settings_runtime_tests "plugin-update-worker-lifecycle")
    set_tests_properties("LeonidaRadio.Settings.plugin-update-worker-lifecycle" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        TIMEOUT 120)
    add_test(NAME "LeonidaRadio.Settings.plugin-update-module-pin"
        COMMAND leonidaradio_settings_runtime_tests "plugin-update-module-pin")
    set_tests_properties("LeonidaRadio.Settings.plugin-update-module-pin" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        TIMEOUT 120)
    add_test(NAME "LeonidaRadio.Settings.plugin-update-worker-contention"
        COMMAND leonidaradio_settings_runtime_tests "plugin-update-worker-contention")
    set_tests_properties("LeonidaRadio.Settings.plugin-update-worker-contention" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        TIMEOUT 120)
    add_test(NAME "LeonidaRadio.Settings.plugin-update-worker-failures"
        COMMAND leonidaradio_settings_runtime_tests "plugin-update-worker-failures")
    set_tests_properties("LeonidaRadio.Settings.plugin-update-worker-failures" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        TIMEOUT 120)
    add_test(NAME "LeonidaRadio.Settings.plugin-update-worker-destructor"
        COMMAND leonidaradio_settings_runtime_tests "plugin-update-worker-destructor")
    set_tests_properties("LeonidaRadio.Settings.plugin-update-worker-destructor" PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        TIMEOUT 120)
endif()
