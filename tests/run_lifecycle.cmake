# A missing import DLL can display a Windows loader dialog before wmain runs.
# Diagnose missing build artifacts before starting the process so CTest fails.
foreach(artifact IN ITEMS TEST_EXECUTABLE VICEHOOK_DLL PLUGIN)
  if(NOT DEFINED ${artifact} OR NOT EXISTS "${${artifact}}")
    message(FATAL_ERROR "Missing lifecycle artifact ${artifact}: ${${artifact}}")
  endif()
endforeach()

execute_process(
  COMMAND "${TEST_EXECUTABLE}" "${SCENARIO}" "${PLUGIN}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE output
  ERROR_VARIABLE errors)
message("${output}${errors}")
if(NOT "${result}" STREQUAL "0")
  message(FATAL_ERROR "Lifecycle scenario ${SCENARIO} failed: ${result}")
endif()
