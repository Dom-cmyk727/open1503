set(ANNO_UI_VERSION_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/anno/ui/version.hpp")
set(OPEN1503_VERSION "" CACHE STRING "Optional explicit release version string (e.g. v0.1.0-alpha.4)")
execute_process(
  COMMAND ${CMAKE_COMMAND}
    "-DPROJECT_VERSION=${PROJECT_VERSION}"
    "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
    "-DOUT_FILE=${ANNO_UI_VERSION_HEADER}"
    "-DVERSION_OVERRIDE=${OPEN1503_VERSION}"
    -P "${PROJECT_SOURCE_DIR}/cmake/GenerateVersion.cmake")
add_custom_target(anno_ui_version
  COMMAND ${CMAKE_COMMAND}
    "-DPROJECT_VERSION=${PROJECT_VERSION}"
    "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
    "-DOUT_FILE=${ANNO_UI_VERSION_HEADER}"
    "-DVERSION_OVERRIDE=${OPEN1503_VERSION}"
    -P "${PROJECT_SOURCE_DIR}/cmake/GenerateVersion.cmake"
  COMMENT "Updating OPEN1503 version header")

add_library(anno_ui
  src/canvas.cpp
  src/i18n.cpp
  src/screens.cpp
)
add_dependencies(anno_ui anno_ui_version)
target_include_directories(anno_ui PUBLIC include "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(anno_ui PUBLIC anno_assets anno_formats anno_net anno_render anno_sim)
target_compile_features(anno_ui PUBLIC cxx_std_20)
anno_target_defaults(anno_ui)

if(ANNO_BUILD_TESTS)
  add_executable(anno_ui_tests
    tests/main.cpp
    tests/ui_test.cpp
  )
  target_link_libraries(anno_ui_tests PRIVATE anno_ui doctest::doctest)
  anno_target_defaults(anno_ui_tests)
  anno_add_doctest(anno_ui_tests)
endif()
