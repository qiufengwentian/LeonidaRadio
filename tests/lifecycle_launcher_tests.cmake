file(MAKE_DIRECTORY "${TEST_DIRECTORY}")
# Deliberately use a directory as the missing host's parent. Nothing is removed
# or renamed in the real build output for this regression check.
set(missing_host "${TEST_DIRECTORY}/absent/ViceHook.dll")
if(EXISTS "${missing_host}")
  message(FATAL_ERROR "The missing-host fixture unexpectedly exists: ${missing_host}")
endif()
execute_process(
  COMMAND "${CMAKE_COMMAND}"
    "-DTEST_EXECUTABLE=${TEST_EXECUTABLE}"
    "-DVICEHOOK_DLL=${missing_host}"
    "-DPLUGIN=${PLUGIN}"
    -DSCENARIO=initialize
    -P "${CMAKE_CURRENT_LIST_DIR}/run_lifecycle.cmake"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE output
  ERROR_VARIABLE errors)
if("${result}" STREQUAL "0" OR NOT "${output}${errors}" MATCHES "Missing lifecycle artifact VICEHOOK_DLL")
  message(FATAL_ERROR "Missing host was not diagnosed: ${result}\n${output}${errors}")
endif()
message("PASS: missing host fails before Windows process startup")
