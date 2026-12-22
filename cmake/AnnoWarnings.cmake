# Strict warnings for project targets (not for fetched dependencies).
#
#   anno_target_defaults(<target> [SANITIZE_NO_RECOVER] [FP_PRECISE])
#
# FP_PRECISE (MSVC): /fp:precise instead of /fp:strict. Without /arch:AVX2 and /fp:contract
# MSVC does not contract a * b + c there either, so the arithmetic is the same IEEE
# binary32/64 as -ffp-contract=off; strict additionally keeps every libm call and isnan
# out of line (the renderer's per-pixel helpers). The render digests decide (render_corpus).
#
# SANITIZE_NO_RECOVER (with ANNO_SANITIZE, GCC/Clang): a UBSan finding in this
# target aborts the process, so a test fails instead of printing a report
# while ctest stays green. Used by the simulation targets, whose gate is
# proven by src/sim/tests/ubsan_probe.cpp. The other
# suites keep the default (recovering) UBSan until a first Linux asan run has
# shown them clean; then the keyword goes onto their targets as well.
function(anno_target_defaults target)
  cmake_parse_arguments(ARG "SANITIZE_NO_RECOVER;FP_PRECISE" "" "" ${ARGN})
  if(MSVC)
    if(ARG_FP_PRECISE)
      target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /fp:precise)
    else()
      target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /fp:strict)
    endif()
    # std::getenv & co. are standard C++; MSVC's C4996 suggestion of the
    # _s variants does not apply to portable code.
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    if(ANNO_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  else()
    target_compile_options(${target} PRIVATE
      -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow
      -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Wnull-dereference
      -ffp-contract=off)
    if(ANNO_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
    if(ANNO_SANITIZE)
      set(san_compile -fsanitize=address,undefined,float-cast-overflow -fno-omit-frame-pointer)
      set(san_link -fsanitize=address,undefined,float-cast-overflow)
      if(ARG_SANITIZE_NO_RECOVER)
        list(APPEND san_compile -fno-sanitize-recover=all)
        list(APPEND san_link -fno-sanitize-recover=all)
      endif()
      target_compile_options(${target} PRIVATE ${san_compile})
      target_link_options(${target} PRIVATE ${san_link})
    endif()
  endif()
endfunction()
