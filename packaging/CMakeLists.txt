cmake_minimum_required(VERSION 3.24)

project(LeonidaRadioTestPackage VERSION 0.1.0 LANGUAGES NONE)

if(NOT WIN32)
  message(FATAL_ERROR "LeonidaRadio test package targets Windows x64")
endif()

set(LEONIDARADIO_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json")
file(READ "${LEONIDARADIO_MANIFEST}" manifest_json)
string(JSON archive_filename GET "${manifest_json}" archive filename)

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

find_program(LEONIDARADIO_PACKAGE_PYTHON NAMES python python3 REQUIRED)

install(FILES "${LEONIDARADIO_PRODUCTION_ASI}"
  DESTINATION "."
  RENAME "LeonidaRadio.asi"
  COMPONENT Runtime)
install(FILES "${LEONIDARADIO_PROJECT_ROOT}/docs/installation.md"
  DESTINATION "LeonidaRadio"
  RENAME "README.md"
  COMPONENT Runtime)
install(FILES
  "${LEONIDARADIO_PROJECT_ROOT}/packaging/locales/zh-CN.json"
  "${LEONIDARADIO_PROJECT_ROOT}/packaging/locales/zh-TW.json"
  "${LEONIDARADIO_PROJECT_ROOT}/packaging/locales/en.json"
  DESTINATION "LeonidaRadio/locales"
  COMPONENT Runtime)
install(FILES
  "${LEONIDARADIO_PROJECT_ROOT}/demos/hud/Maple.ttf"
  "${LEONIDARADIO_PROJECT_ROOT}/demos/hud/LICENSE.txt"
  DESTINATION "LeonidaRadio/fonts"
  COMPONENT Runtime)
install(FILES "${LEONIDARADIO_PROJECT_ROOT}/LICENSE"
  DESTINATION "LeonidaRadio/licenses"
  RENAME "LeonidaRadio-GPL-3.0.txt"
  COMPONENT Runtime)
install(CODE "
  foreach(directory config profiles fonts locales resources overrides cache logs)
    file(MAKE_DIRECTORY \"\${CMAKE_INSTALL_PREFIX}/LeonidaRadio/\${directory}\")
  endforeach()
" COMPONENT Runtime)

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
  DEPENDS
    "${LEONIDARADIO_PRODUCTION_ASI}"
    "${LEONIDARADIO_MANIFEST}"
    "${CMAKE_CURRENT_SOURCE_DIR}/make_package.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/locales/zh-CN.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/locales/zh-TW.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/locales/en.json"
    "${LEONIDARADIO_PROJECT_ROOT}/docs/installation.md"
    "${LEONIDARADIO_PROJECT_ROOT}/demos/hud/Maple.ttf"
    "${LEONIDARADIO_PROJECT_ROOT}/demos/hud/LICENSE.txt"
    "${LEONIDARADIO_PROJECT_ROOT}/LICENSE"
  COMMENT "Assembling reproducible LeonidaRadio test ZIP"
  VERBATIM)

include(CTest)
if(BUILD_TESTING)
  find_program(LEONIDARADIO_PACKAGE_NODE NAMES node REQUIRED)
  set(LEONIDARADIO_PACKAGE_TEST "${CMAKE_CURRENT_SOURCE_DIR}/../tests/packaging.test.cjs")
  add_test(
    NAME LeonidaRadio.Packaging.Contents
    COMMAND "${LEONIDARADIO_PACKAGE_NODE}" --test "${LEONIDARADIO_PACKAGE_TEST}"
    WORKING_DIRECTORY "${LEONIDARADIO_PROJECT_ROOT}")
  set_tests_properties(LeonidaRadio.Packaging.Contents PROPERTIES
    LABELS "Packaging"
    TIMEOUT 60
    ENVIRONMENT "LEONIDARADIO_PACKAGE_ACCEPTANCE=0")
  add_test(
    NAME LeonidaRadio.Packaging.Acceptance
    COMMAND "${LEONIDARADIO_PACKAGE_NODE}" --test "${LEONIDARADIO_PACKAGE_TEST}"
    WORKING_DIRECTORY "${LEONIDARADIO_PROJECT_ROOT}")
  set_tests_properties(LeonidaRadio.Packaging.Acceptance PROPERTIES
    LABELS "Packaging"
    TIMEOUT 600
    ENVIRONMENT "LEONIDARADIO_PACKAGE_ACCEPTANCE=1")
endif()
