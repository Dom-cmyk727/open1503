# anno_audio: Windows SDL3 WASAPI audio engine + PCM & IMA-ADPCM WAV decoder (fixes ISS-108).
add_library(anno_audio
  src/wav_decoder.cpp
  src/audio_engine.cpp
)
target_include_directories(anno_audio PUBLIC include)
target_link_libraries(anno_audio PUBLIC anno_formats)
if(ANNO_BUILD_VIEWER)
  target_link_libraries(anno_audio PRIVATE SDL3::SDL3)
  target_compile_definitions(anno_audio PRIVATE ANNO_AUDIO_SDL3=1)
endif()
target_compile_features(anno_audio PUBLIC cxx_std_20)
anno_target_defaults(anno_audio)

if(ANNO_BUILD_TESTS)
  add_executable(anno_audio_tests
    tests/main.cpp
    tests/audio_test.cpp
  )
  target_link_libraries(anno_audio_tests PRIVATE anno_audio anno_test_support doctest::doctest)
  if(ANNO_BUILD_VIEWER)
    target_link_libraries(anno_audio_tests PRIVATE SDL3::SDL3)
    target_compile_definitions(anno_audio_tests PRIVATE ANNO_AUDIO_SDL3=1)
  endif()
  anno_target_defaults(anno_audio_tests)
  anno_add_doctest(anno_audio_tests)
endif()
