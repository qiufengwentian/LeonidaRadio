cmake_minimum_required(VERSION 3.24)

project(LeonidaRadioTestPackage VERSION 0.1.0 LANGUAGES NONE)

if(NOT WIN32)
  message(FATAL_ERROR "LeonidaRadio test package targets Windows x64")
endif()

set(LEONIDARADIO_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json")
file(READ "${LEONIDARADIO_MANIFEST}" manifest_json)
string(JSON manifest_schema_version GET "${manifest_json}" schema_version)
string(JSON archive_filename GET "${manifest_json}" archive filename)
string(JSON package_executable GET "${manifest_json}" executable)
string(JSON package_companion GET "${manifest_json}" companion)
string(JSON json_file_count ERROR_VARIABLE json_error LENGTH "${manifest_json}" files)
if(NOT json_error STREQUAL "NOTFOUND")
  message(FATAL_ERROR "Packaging manifest has no files object: ${json_error}")
endif()
set(file_count "${json_file_count}")
string(JSON directory_count LENGTH "${manifest_json}" directories)
if(NOT manifest_schema_version STREQUAL "2")
  message(FATAL_ERROR "Unsupported packaging manifest schema version: ${manifest_schema_version}")
endif()
if(file_count EQUAL 0 OR NOT package_executable OR NOT package_companion OR NOT archive_filename)
  message(FATAL_ERROR "Packaging manifest must describe an executable, companion, archive and at least one resource")
endif()

set(LEONIDARADIO_PRODUCTION_ASI "" CACHE PATH "Real Release-built LeonidaRadio.asi from the production target")
if(NOT LEONIDARADIO_PRODUCTION_ASI)
  message(FATAL_ERROR "Pass -DLEONIDARADIO_PRODUCTION_ASI=<path to the real Release-built LeonidaRadio.asi>")
endif()
cmake_path(ABSOLUTE_PATH LEONIDARADIO_PRODUCTION_ASI BASE_DIRECTORY "${CMAKE_BINARY_DIR}")
if(NOT EXISTS "${LEONIDARADIO_PRODUCTION_ASI}" OR IS_DIRECTORY "${LEONIDARADIO_PRODUCTION_ASI}")
  message(FATAL_ERROR "Production ASI was not found: ${LEONIDARADIO_PRODUCTION_ASI}")
endif()

set(LEONIDARADIO_PACKAGE_OUTPUT_DIR "${CMAKE_BINARY_DIR}/dist")
set(LEONIDARADIO_PACKAGE_STAGE "${CMAKE_BINARY_DIR}/stage/root")
set(LEONIDARADIO_PACKAGE_ARCHIVE "${LEONIDARADIO_PACKAGE_OUTPUT_DIR}/${archive_filename}")
set(LEONIDARADIO_PROJECT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(LEONIDARADIO_PACKAGE_DEPENDENCIES
  "${LEONIDARADIO_PRODUCTION_ASI}"
  "${LEONIDARADIO_MANIFEST}"
  "${CMAKE_CURRENT_SOURCE_DIR}/make_package.py")

install(FILES "${LEONIDARADIO_PRODUCTION_ASI}"
  DESTINATION "."
  RENAME "${package_executable}"
  COMPONENT Runtime)

set(install_empty_directories "")
math(EXPR last_file "${file_count} - 1")
foreach(index RANGE 0 ${last_file})
  string(JSON installed_relative MEMBER "${manifest_json}" files ${index})
  string(JSON source_relative GET "${manifest_json}" files "${installed_relative}")
  string(REPLACE "/" ";" installed_parts "${installed_relative}")
  string(REPLACE "/" ";" source_parts "${source_relative}")
  list(POP_BACK installed_parts installed_name)
  list(LENGTH installed_parts installed_parent_count)
  list(JOIN installed_parts "/" installed_parent)
  if(installed_parent_count GREATER 0)
    set(install_destination "${package_companion}/${installed_parent}")
  else()
    set(install_destination "${package_companion}")
  endif()
  if(NOT EXISTS "${LEONIDARADIO_PROJECT_ROOT}/${source_relative}" OR IS_DIRECTORY "${LEONIDARADIO_PROJECT_ROOT}/${source_relative}")
    message(FATAL_ERROR "Manifest resource was not found: ${source_relative}")
  endif()
  install(FILES "${LEONIDARADIO_PROJECT_ROOT}/${source_relative}"
    DESTINATION "${install_destination}"
    RENAME "${installed_name}"
    COMPONENT Runtime)
  list(APPEND LEONIDARADIO_PACKAGE_DEPENDENCIES "${LEONIDARADIO_PROJECT_ROOT}/${source_relative}")
endforeach()

if(directory_count GREATER 0)
  math(EXPR last_directory "${directory_count} - 1")
  foreach(index RANGE 0 ${last_directory})
    string(JSON empty_directory GET "${manifest_json}" directories ${index})
    string(REPLACE "/" ";" empty_parts "${empty_directory}")
    list(JOIN empty_parts "/" empty_directory_suffix)
    string(APPEND install_empty_directories
      "file(MAKE_DIRECTORY \"\${CMAKE_INSTALL_PREFIX}/${package_companion}/${empty_directory_suffix}\")\n")
  endforeach()
  install(CODE "${install_empty_directories}" COMPONENT Runtime)
endif()

if(NOT LEONIDARADIO_PACKAGE_PYTHON AND DEFINED ENV{LEONIDARADIO_PACKAGE_PYTHON}
    AND NOT "$ENV{LEONIDARADIO_PACKAGE_PYTHON}" STREQUAL "")
  set(LEONIDARADIO_PACKAGE_PYTHON "$ENV{LEONIDARADIO_PACKAGE_PYTHON}"
    CACHE FILEPATH "Python 3.14.6 used to create the reproducible archive")
endif()
find_program(LEONIDARADIO_PACKAGE_PYTHON NAMES python python3 REQUIRED)
if(NOT EXISTS "${LEONIDARADIO_PACKAGE_PYTHON}" OR IS_DIRECTORY "${LEONIDARADIO_PACKAGE_PYTHON}")
  message(FATAL_ERROR "Python 3.14.6 executable was not found: ${LEONIDARADIO_PACKAGE_PYTHON}")
endif()
add_custom_target(package
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${LEONIDARADIO_PACKAGE_OUTPUT_DIR}"
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${CMAKE_BINARY_DIR}/stage"
  COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_BINARY_DIR}" --prefix "${LEONIDARADIO_PACKAGE_STAGE}" --component Runtime
  COMMAND "${LEONIDARADIO_PACKAGE_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/make_package.py"
    --stage "${LEONIDARADIO_PACKAGE_STAGE}"
    --output "${LEONIDARADIO_PACKAGE_ARCHIVE}"
    --manifest "${LEONIDARADIO_MANIFEST}"
    --source-root "${LEONIDARADIO_PROJECT_ROOT}"
    --asi-source "${LEONIDARADIO_PRODUCTION_ASI}"
  DEPENDS ${LEONIDARADIO_PACKAGE_DEPENDENCIES}
  COMMENT "Assembling reproducible LeonidaRadio test ZIP"
  VERBATIM)

include(CTest)
if(BUILD_TESTING)
  find_program(LEONIDARADIO_PACKAGE_NODE NAMES node REQUIRED)
  set(LEONIDARADIO_PACKAGE_TEST "${CMAKE_CURRENT_SOURCE_DIR}/../tests/packaging.test.cjs")
  set(packaging_test_environment
    "LEONIDARADIO_PACKAGE_CMAKE=${CMAKE_COMMAND}"
    "LEONIDARADIO_PACKAGE_PYTHON=${LEONIDARADIO_PACKAGE_PYTHON}")
  foreach(variable
      LEONIDARADIO_PACKAGE_SDK
      LEONIDARADIO_VICEHOOK_SDK
      LEONIDARADIO_PACKAGE_GENERATOR
      LEONIDARADIO_PACKAGE_GENERATOR_PLATFORM
      LEONIDARADIO_PACKAGE_DEVELOPER_COMMAND
      LEONIDARADIO_PREBUILT_ASI)
    if(DEFINED ENV{${variable}} AND NOT "$ENV{${variable}}" STREQUAL "")
      list(APPEND packaging_test_environment "${variable}=$ENV{${variable}}")
    endif()
  endforeach()
  add_test(
    NAME LeonidaRadio.Packaging.Contents
    COMMAND "${LEONIDARADIO_PACKAGE_NODE}" --test "${LEONIDARADIO_PACKAGE_TEST}"
    WORKING_DIRECTORY "${LEONIDARADIO_PROJECT_ROOT}")
  set_tests_properties(LeonidaRadio.Packaging.Contents PROPERTIES
    LABELS "Packaging"
    TIMEOUT 60
    ENVIRONMENT "${packaging_test_environment};LEONIDARADIO_PACKAGE_ACCEPTANCE=0"
    ENVIRONMENT_MODIFICATION "LEONIDARADIO_PACKAGE_ACCEPTANCE=set:0")
  add_test(
    NAME LeonidaRadio.Packaging.Acceptance
    COMMAND "${LEONIDARADIO_PACKAGE_NODE}" --test "${LEONIDARADIO_PACKAGE_TEST}"
    WORKING_DIRECTORY "${LEONIDARADIO_PROJECT_ROOT}")
  set_tests_properties(LeonidaRadio.Packaging.Acceptance PROPERTIES
    LABELS "Packaging"
    TIMEOUT 600
    ENVIRONMENT "${packaging_test_environment};LEONIDARADIO_PACKAGE_ACCEPTANCE=1"
    ENVIRONMENT_MODIFICATION "LEONIDARADIO_PACKAGE_ACCEPTANCE=set:1")
endif()
