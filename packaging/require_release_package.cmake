if(ROOT_CONFIG STREQUAL "Release")
  return()
endif()

if(ROOT_MULTI_CONFIG)
  message(FATAL_ERROR
    "The root package target only packages Release production output; configuration '${ROOT_CONFIG}' was selected. Re-run: cmake --build \"${ROOT_BUILD_DIR}\" --config Release --target package")
endif()

message(FATAL_ERROR
  "The root package target only packages Release production output; this single-config build tree was configured as '${ROOT_CONFIG}'. Configure a Release build tree, then re-run: cmake --build <release-build-directory> --target package")
