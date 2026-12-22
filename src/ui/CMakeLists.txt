add_library(anno_ui
  src/canvas.cpp
  src/i18n.cpp
  src/screens.cpp
)
target_include_directories(anno_ui PUBLIC include)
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
