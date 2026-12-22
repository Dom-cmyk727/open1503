# Runs `anno-sim-replay scenario` on one scenario of the game directory:
#   cmake -DPROG=<exe> -DSCENE=<path relative to Scenes> -DTICKS=<n> [-DEXPECT=<regex>]
#         -P RunScenarioTool.cmake
# Skips (the "skipping:" line, SKIP_REGULAR_EXPRESSION) when ANNO1503_GAME_DIR is not
# set; by default requires exit 0 and clean invariants. A refusal case must set
# EXPECT_RC and EXPECT explicitly, and is never a playable-scenario proof.
if(DEFINED EXPECT_RC AND NOT EXPECT_RC EQUAL 0 AND NOT DEFINED EXPECT)
  message(FATAL_ERROR "a refusal case requires an expected diagnostic")
endif()
if(NOT PROG OR NOT SCENE OR NOT DEFINED TICKS)
  message(FATAL_ERROR "RunScenarioTool.cmake: pass -DPROG, -DSCENE and -DTICKS")
endif()
if("$ENV{ANNO1503_GAME_DIR}" STREQUAL "")
  message("skipping: ANNO1503_GAME_DIR not set")
  return()
endif()
set(_scene_path "$ENV{ANNO1503_GAME_DIR}/Scenes/${SCENE}")
# History Edition keeps its scenarios under Languages/<lang>/Scenes (English, else German).
foreach(_lang Eng Ger)
  if(NOT EXISTS "${_scene_path}" AND EXISTS "$ENV{ANNO1503_GAME_DIR}/Languages/${_lang}/Scenes/${SCENE}")
    set(_scene_path "$ENV{ANNO1503_GAME_DIR}/Languages/${_lang}/Scenes/${SCENE}")
  endif()
endforeach()
execute_process(COMMAND "${PROG}" scenario "${_scene_path}" --ticks ${TICKS}
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT DEFINED EXPECT_RC)
  set(EXPECT_RC 0)
endif()
if(NOT rc STREQUAL "${EXPECT_RC}")
  message(FATAL_ERROR "exit status ${rc}:\n${out}${err}")
endif()
if(EXPECT_RC EQUAL 0 AND NOT out MATCHES "check_invariants clean")
  message(FATAL_ERROR "no clean check_invariants:\n${out}${err}")
endif()
# Optional: a regular expression the output must also match (-DEXPECT=...).
if(DEFINED EXPECT AND NOT out MATCHES "${EXPECT}")
  message(FATAL_ERROR "the output does not match '${EXPECT}':\n${out}${err}")
endif()
message(STATUS "${out}")
