# Run with cmake -DSOAK=<absolute path to anno-mp-soak> -P check_smoke.cmake.
# Requires the same ANNO1503_GAME_DIR as the soak. No saved game or GPU needed.
cmake_minimum_required(VERSION 3.24)
if(NOT EXISTS "${SOAK}" OR NOT IS_DIRECTORY "$ENV{ANNO1503_GAME_DIR}")
  message(FATAL_ERROR "Set SOAK and ANNO1503_GAME_DIR to the executable and HE directory.")
endif()

function(check_soak scenario expected verdict detail)
  execute_process(
    COMMAND "${SOAK}" --players 4 --human-peers 4 --map-size small --preage-mins 0
            --gpu-clients 0 --wan wan --duration-sec 60 --drain-sec 15 ${ARGN}
    RESULT_VARIABLE status ERROR_VARIABLE log TIMEOUT 90)
  if(NOT "${status}" STREQUAL "${expected}" OR NOT log MATCHES "MP_SOAK ${verdict} "
     OR NOT log MATCHES "${detail}")
    message(FATAL_ERROR "${scenario} returned ${status}\n${log}")
  endif()
  if(expected EQUAL 0)
    if(NOT log MATCHES "peers=4/4" OR NOT log MATCHES "barriers=2"
       OR NOT log MATCHES "waiting=none" OR NOT log MATCHES "duplicate_or_unknown=0")
      message(FATAL_ERROR "${scenario} incomplete verification\n${log}")
    endif()
  elseif(log MATCHES "MP_SOAK PASS ")
    message(FATAL_ERROR "${scenario} produced a contradictory pass")
  endif()
  message(STATUS "${scenario} ${verdict} (${status})")
endfunction()

check_soak(no_deadline 2 INCOMPLETE "barriers=0" --no-chaos --max-turns 20 --drain-sec 0)
check_soak(absent_seat 2 INCOMPLETE "reserved seat never attempted" --max-turns 20)
check_soak(control 0 PASS "no_echo=0" --no-chaos --max-turns 60 --require-all-orders)
check_soak(join_during_pause 0 PASS "jip=1" --pause-join --max-turns 165 --chaos-every-turns 80)
# A cutoff just after the fault was scheduled must wait for repair.
check_soak(repair_at_cutoff 0 PASS "resync=1" --max-turns 962 --chaos-every-turns 240)
# Finish through a migration and let the old host return before accepting the result.
check_soak(migration 0 PASS "migrations=1" --max-turns 1210 --chaos-every-turns 240 --economy)
