cmake_minimum_required(VERSION 3.24)

project(leonidaradio_settings LANGUAGES CXX)

add_library(leonidaradio_settings STATIC
    src/settings_core.cpp
    src/settings_store.cpp
    src/settings_ui.cpp)
target_include_directories(leonidaradio_settings PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(leonidaradio_settings PUBLIC cxx_std_20)
if(WIN32)
    target_link_libraries(leonidaradio_settings PUBLIC
        leonidaradio_hud d2d1 dwrite dwmapi windowscodecs ole32)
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
    add_test(NAME leonidaradio_settings_runtime_tests
        COMMAND leonidaradio_settings_runtime_tests)
    set_tests_properties(leonidaradio_settings_runtime_tests PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        SKIP_RETURN_CODE 77)
endif()
