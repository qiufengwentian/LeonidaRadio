cmake_minimum_required(VERSION 3.24)

project(leonidaradio_hud LANGUAGES CXX)

add_library(leonidaradio_hud STATIC
    src/font.cpp
    src/layout.cpp
    src/render.cpp
    src/overlay.cpp)
target_include_directories(leonidaradio_hud PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(leonidaradio_hud PUBLIC cxx_std_20)
if(WIN32)
    target_link_libraries(leonidaradio_hud PUBLIC
        d2d1 dwrite dwmapi windowscodecs ole32 d3d11 dxgi dcomp user32)
    target_compile_definitions(leonidaradio_hud PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_hud PRIVATE /W4 /WX /utf-8)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(leonidaradio_hud_font_tests
        tests/hud_font_tests.cpp)
    target_link_libraries(leonidaradio_hud_font_tests PRIVATE leonidaradio_hud)
    target_compile_definitions(leonidaradio_hud_font_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_hud_font_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_hud_font_tests COMMAND leonidaradio_hud_font_tests)
    set_tests_properties(leonidaradio_hud_font_tests PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../..")

    add_executable(leonidaradio_hud_layout_tests
        tests/hud_layout_tests.cpp)
    target_link_libraries(leonidaradio_hud_layout_tests PRIVATE leonidaradio_hud)
    target_compile_definitions(leonidaradio_hud_layout_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_hud_layout_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_hud_layout_tests COMMAND leonidaradio_hud_layout_tests)
    set_tests_properties(leonidaradio_hud_layout_tests PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../..")

    add_executable(leonidaradio_hud_render_tests
        tests/hud_render_tests.cpp)
    target_link_libraries(leonidaradio_hud_render_tests PRIVATE leonidaradio_hud)
    target_compile_definitions(leonidaradio_hud_render_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_hud_render_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_hud_render_tests COMMAND leonidaradio_hud_render_tests)
    set_tests_properties(leonidaradio_hud_render_tests PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../..")

    add_executable(leonidaradio_hud_overlay_tests
        tests/hud_overlay_tests.cpp)
    target_link_libraries(leonidaradio_hud_overlay_tests PRIVATE
        leonidaradio_hud dwmapi windowsapp runtimeobject)
    target_compile_definitions(leonidaradio_hud_overlay_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_hud_overlay_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_hud_overlay_tests COMMAND leonidaradio_hud_overlay_tests)
    set_tests_properties(leonidaradio_hud_overlay_tests PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        SKIP_RETURN_CODE 77)

    add_executable(leonidaradio_hud_capture_tests
        tests/hud_capture_tests.cpp)
    target_link_libraries(leonidaradio_hud_capture_tests PRIVATE
        leonidaradio_hud dwmapi windowsapp runtimeobject)
    target_compile_definitions(leonidaradio_hud_capture_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_hud_capture_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_hud_capture_tests COMMAND leonidaradio_hud_capture_tests)
    set_tests_properties(leonidaradio_hud_capture_tests PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        SKIP_RETURN_CODE 77)

    add_library(leonidaradio_hud_lifecycle_dll SHARED
        tests/hud_lifecycle_dll.cpp)
    target_link_libraries(leonidaradio_hud_lifecycle_dll PRIVATE leonidaradio_hud)
    target_compile_features(leonidaradio_hud_lifecycle_dll PRIVATE cxx_std_20)
    target_compile_definitions(leonidaradio_hud_lifecycle_dll PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_hud_lifecycle_dll PRIVATE /W4 /WX /utf-8)
    add_executable(leonidaradio_hud_lifecycle_tests
        tests/hud_lifecycle_tests.cpp)
    add_dependencies(leonidaradio_hud_lifecycle_tests leonidaradio_hud_lifecycle_dll)
    target_link_libraries(leonidaradio_hud_lifecycle_tests PRIVATE)
    target_compile_features(leonidaradio_hud_lifecycle_tests PRIVATE cxx_std_20)
    target_compile_definitions(leonidaradio_hud_lifecycle_tests PRIVATE
        NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(leonidaradio_hud_lifecycle_tests PRIVATE /W4 /WX /utf-8)
    add_test(NAME leonidaradio_hud_lifecycle_tests COMMAND leonidaradio_hud_lifecycle_tests)
    set_tests_properties(leonidaradio_hud_lifecycle_tests PROPERTIES
        ENVIRONMENT "LEONIDARADIO_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../.."
        SKIP_RETURN_CODE 77)
endif()
