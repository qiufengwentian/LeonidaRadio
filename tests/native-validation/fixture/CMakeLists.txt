cmake_minimum_required(VERSION 3.24)

project(native_validation_fixture LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)

add_test(NAME pass COMMAND "${CMAKE_COMMAND}" -E echo pass)

add_test(NAME write-output COMMAND
    "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/write_output.cmake")
set_tests_properties(write-output PROPERTIES
    ENVIRONMENT
        "LEONIDARADIO_TEST_OUTPUT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/.tmp/write-output")

add_test(NAME bad-vicehook COMMAND
    "${CMAKE_COMMAND}" -E echo bad-vicehook
    "-DVICEHOOK_DLL=${CMAKE_CURRENT_SOURCE_DIR}/.tmp/bad/ViceHook.dll")

add_test(NAME path-vicehook COMMAND
    "${CMAKE_COMMAND}" -E echo path-vicehook)
set_tests_properties(path-vicehook PROPERTIES
    ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${CMAKE_CURRENT_SOURCE_DIR}/.tmp/path-bad")

add_test(NAME env-output-blocked COMMAND
    "${CMAKE_COMMAND}" -E echo env-output-blocked)
set_tests_properties(env-output-blocked PROPERTIES
    ENVIRONMENT
        "LEONIDARADIO_TEST_OUTPUT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/.tmp/blocked-output")

add_executable(compiled_output_test compiled_output_test.cpp)
target_include_directories(compiled_output_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(compiled_output_test PRIVATE
    "LEONIDARADIO_TEST_OUTPUT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/.tmp/blocked-compiled-output")
add_test(NAME compiled-output-blocked COMMAND compiled_output_test)

add_test(NAME command-output-blocked COMMAND
    "${CMAKE_COMMAND}"
        "-DTEST_DIRECTORY=${CMAKE_CURRENT_SOURCE_DIR}/.tmp/blocked-command-output"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/command_output.cmake")

add_test(NAME command-output-written COMMAND
    "${CMAKE_COMMAND}"
        "-DTEST_DIRECTORY=${CMAKE_CURRENT_SOURCE_DIR}/.tmp/command-output"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/command_output.cmake")

# Records the TEMP/TMP a child process actually sees, so the harness can prove
# the child runs inside the project .tmp instead of the system temp directory.
add_test(NAME probe-temp-env COMMAND
    "${CMAKE_COMMAND}"
        "-DTEST_DIRECTORY=${CMAKE_CURRENT_SOURCE_DIR}/.tmp/temp-env"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/probe_temp_env.cmake")

# Declares an output directory on C:. The validation script has to reject it
# during the output preflight, before CTest runs and before anything is
# created there.
add_test(NAME c-drive-output-blocked COMMAND
    "${CMAKE_COMMAND}" -E echo c-drive-output-blocked)
set_tests_properties(c-drive-output-blocked PROPERTIES
    ENVIRONMENT
        "LEONIDARADIO_TEST_OUTPUT_DIR=C:/lr-native-validation-output-blocked")

add_library(dynamic_hud SHARED dynamic_dll.cpp)
set_target_properties(dynamic_hud PROPERTIES
    OUTPUT_NAME "leonidaradio_hud_lifecycle_dll")
add_executable(dynamic_test dynamic_test.cpp)
add_dependencies(dynamic_test dynamic_hud)
add_test(NAME dynamic-hud COMMAND "$<TARGET_FILE:dynamic_test>")
