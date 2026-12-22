#!/usr/bin/env bash
# The native Linux gate: builds OPEN1503 with GCC and Clang, runs ctest without game files, runs
# an ASan/UBSan build, and optionally runs the game-file tests and a short headless start of the
# game. It is the Linux counterpart of wsl_gate.sh, but it builds the checkout it lives in with
# the CMake presets (linux-gcc, linux-clang, linux-asan), so it needs no WSL path handling.
#
# Usage: tools/test/linux_gate.sh [options]
#   --quick              GCC build and ctest without game files only.
#   --keep-going         run every stage even after one failed (default: stop at the first FAIL).
#   --no-clang           skip the Clang build and its ctest.
#   --no-asan            skip the ASan/UBSan stage.
#   --game-dir DIR       also run ctest with the game files in DIR. ANNO1503_GAME_DIR or
#                        OPEN1503_GAME_DIR in the environment do the same.
#   --strict-game-data   failures with game files fail the gate (default: reported as WARN, since
#                        many of those tests compare against values recorded on one installation).
#   --smoke              start the game headless: --mp-self-test and --interactive-smoke. Needs
#                        gamescope (preferred) or Xvfb with a Vulkan driver; skipped otherwise.
#   --jobs N             parallel build and test jobs (default: nproc).
#   --logs DIR           where the logs go (default: build/linux-gate/<tag>).
#   --tag TAG            names this run (default: date +%Y%m%d-%H%M%S).
#   --cmake-arg ARG      extra argument for every configure step; repeatable. For an offline
#                        build, e.g. --cmake-arg -DFETCHCONTENT_SOURCE_DIR_WGPU_NATIVE=/path.
#
# Known failures: tools/test/linux_gate_known_failures.txt lists ctest names that fail for
# reasons that have nothing to do with Linux, one per line with the reason. They are not hidden:
# the summary names every one of them. A listed test that fails is reported as "known"; a listed
# test that passes is reported as "fixed, remove it from the list". Any other failure fails the
# stage. Delete a line once its cause is fixed.
#
# Exit code: 0 when no stage is FAIL, 1 otherwise, 2 for a usage error.
set -u

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
KNOWN_FILE=$ROOT/tools/test/linux_gate_known_failures.txt
QUICK=0
KEEP_GOING=0
NO_CLANG=0
NO_ASAN=0
GAME_DIR=${ANNO1503_GAME_DIR:-${OPEN1503_GAME_DIR:-}}
STRICT_GAME_DATA=0
SMOKE=0
JOBS=$(nproc 2>/dev/null || echo 4)
TAG=$(date +%Y%m%d-%H%M%S)
LOGS=""
CMAKE_ARGS=()

usage() { sed -n '6,22p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2; exit 2; }
while [ $# -gt 0 ]; do
  case "$1" in
    --quick) QUICK=1; shift ;;
    --keep-going) KEEP_GOING=1; shift ;;
    --no-clang) NO_CLANG=1; shift ;;
    --no-asan) NO_ASAN=1; shift ;;
    --game-dir) [ $# -ge 2 ] || usage; GAME_DIR=$2; shift 2 ;;
    --strict-game-data) STRICT_GAME_DATA=1; shift ;;
    --smoke) SMOKE=1; shift ;;
    --jobs) [ $# -ge 2 ] || usage; JOBS=$2; shift 2 ;;
    --logs) [ $# -ge 2 ] || usage; LOGS=$2; shift 2 ;;
    --tag) [ $# -ge 2 ] || usage; TAG=$2; shift 2 ;;
    --cmake-arg) [ $# -ge 2 ] || usage; CMAKE_ARGS+=("$2"); shift 2 ;;
    -h|--help) usage ;;
    *) echo "unknown option: $1" >&2; usage ;;
  esac
done
if [ "$(uname -s)" != "Linux" ]; then
  echo "linux_gate.sh runs on Linux only" >&2
  exit 2
fi

LOGS=${LOGS:-$ROOT/build/linux-gate/$TAG}
if [ -e "$LOGS/summary.txt" ]; then
  echo "refusing to overwrite $LOGS/summary.txt; pass another --tag or --logs" >&2
  exit 2
fi
mkdir -p "$LOGS"
SUMMARY=$LOGS/summary.txt
RESULTS=()
OVERALL=0
STOPPED=0

note() { printf '%s\n' "$*" | tee -a "$SUMMARY"; }
# record STAGE STATUS DETAIL: one summary line per stage. STATUS is PASS, FAIL, WARN or SKIP.
record() {
  local line
  line=$(printf '%-14s %-4s %s' "$1" "$2" "$3")
  RESULTS+=("$line")
  note "$line"
  if [ "$2" = FAIL ]; then
    OVERALL=1
    if [ "$KEEP_GOING" -eq 0 ]; then
      STOPPED=1
    fi
  fi
}
should_run() { [ "$STOPPED" -eq 0 ]; }

# The known-failure names, without comments and blank lines.
KNOWN=()
if [ -f "$KNOWN_FILE" ]; then
  while IFS= read -r line; do
    line=${line%%#*}
    line=$(printf '%s' "$line" | tr -d '[:space:]')
    [ -n "$line" ] && KNOWN+=("$line")
  done < "$KNOWN_FILE"
fi
is_known() {
  local k
  for k in "${KNOWN[@]}"; do
    [ "$k" = "$1" ] && return 0
  done
  return 1
}

note "OPEN1503 Linux gate, tag $TAG"
note "source $ROOT, head $(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown), dirty files $(git -C "$ROOT" status --short 2>/dev/null | wc -l)"
note "host $(uname -srm), $(g++ --version 2>/dev/null | head -1), $(clang++ --version 2>/dev/null | head -1)"
note "logs $LOGS"
note ""

# configure_build PRESET: configure (once) and build one preset. Prints "warnings=N".
configure_build() {
  local preset=$1 bdir=$ROOT/build/$1 rc
  if [ ! -f "$bdir/CMakeCache.txt" ]; then
    cmake --preset "$preset" -S "$ROOT" "${CMAKE_ARGS[@]}" > "$LOGS/configure-$preset.log" 2>&1
    rc=$?
    if [ $rc -ne 0 ]; then
      echo "configure failed (rc=$rc), see configure-$preset.log"
      return 1
    fi
  fi
  ( cd "$ROOT" && cmake --build --preset "$preset" -j "$JOBS" ) > "$LOGS/build-$preset.log" 2>&1
  rc=$?
  local warnings
  warnings=$(grep -c 'warning:' "$LOGS/build-$preset.log")
  if [ $rc -ne 0 ]; then
    echo "build failed (rc=$rc), $(grep -c 'error:' "$LOGS/build-$preset.log") errors, see build-$preset.log"
    return 1
  fi
  echo "built, $warnings new warnings in this build step"
}

# run_ctest NAME BUILD_DIR [GAME_DIR] [CTEST_ARGS...]: runs ctest and sorts the failures into known and new.
# Prints the detail text; returns 0 (pass), 1 (new failures) or 2 (ctest did not run).
run_ctest() {
  local name=$1 bdir=$2 gdir=${3:-} log=$LOGS/ctest-$1.log rc
  shift 3 2>/dev/null || shift $#
  local extra=("$@")
  (
    cd "$bdir" || exit 3
    unset DISPLAY WAYLAND_DISPLAY ANNO1503_GAME_DIR OPEN1503_GAME_DIR
    export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
    if [ -n "$gdir" ]; then
      export ANNO1503_GAME_DIR=$gdir
    fi
    ctest -j "$JOBS" --timeout 900 --output-on-failure "${extra[@]}"
  ) > "$log" 2>&1
  rc=$?
  local total failed_names=() t
  total=$(sed -n 's/.*tests passed, [0-9]* tests failed out of \([0-9]*\).*/\1/p' "$log" | tail -1)
  if [ -z "$total" ]; then
    echo "ctest did not finish (rc=$rc), see ctest-$name.log"
    return 2
  fi
  local skipped
  skipped=$(sed -n '/The following tests did not run:/,/^$/p' "$log" | grep -c '(Skipped)\|(Not Run)')
  while IFS= read -r t; do
    [ -n "$t" ] && failed_names+=("$t")
  done < <(sed -n '/The following tests FAILED:/,/^Errors while running/p' "$log" |
           sed -n 's/^[[:space:]]*[0-9]* - \([^ ]*\) .*/\1/p')
  local known_hit=() new_fail=() fixed=()
  for t in "${failed_names[@]}"; do
    if [ -z "$gdir" ] && is_known "$t"; then known_hit+=("$t"); else new_fail+=("$t"); fi
  done
  if [ -z "$gdir" ]; then
    for t in "${KNOWN[@]}"; do
      local hit=0 f
      for f in "${failed_names[@]}"; do [ "$f" = "$t" ] && hit=1; done
      [ $hit -eq 0 ] && fixed+=("$t")
    done
  fi
  local passed=$(( total - ${#failed_names[@]} - skipped ))
  local text="$total tests, $passed passed, $skipped skipped, ${#failed_names[@]} failed"
  if [ ${#known_hit[@]} -gt 0 ]; then
    text+=" (${#known_hit[@]} known: ${known_hit[*]})"
  fi
  if [ ${#fixed[@]} -gt 0 ]; then
    text+="; passing now, remove from the known list: ${fixed[*]}"
  fi
  if [ ${#new_fail[@]} -gt 0 ]; then
    printf '%s\n' "${new_fail[@]}" > "$LOGS/ctest-$name-failures.txt"
    text+="; ${#new_fail[@]} not known, listed in ctest-$name-failures.txt"
    echo "$text"
    return 1
  fi
  echo "$text"
  return 0
}

stage_build() {
  local stage=$1 preset=$2 detail
  if ! should_run; then record "$stage" SKIP "an earlier stage failed"; return; fi
  if detail=$(configure_build "$preset"); then
    record "$stage" PASS "$detail"
  else
    record "$stage" FAIL "$detail"
  fi
}

stage_ctest() {
  local stage=$1 preset=$2 gdir=${3:-} detail rc
  shift 3 2>/dev/null || shift $#
  local extra=("$@")
  if ! should_run; then record "$stage" SKIP "an earlier stage failed"; return; fi
  if [ ! -x "$ROOT/build/$preset/src/app/open1503" ]; then
    record "$stage" SKIP "no build in build/$preset"
    return
  fi
  detail=$(run_ctest "$stage" "$ROOT/build/$preset" "$gdir" "${extra[@]}")
  rc=$?
  if [ ${#extra[@]} -gt 0 ]; then
    detail+=" [ctest ${extra[*]}]"
  fi
  if [ $rc -eq 0 ]; then
    record "$stage" PASS "$detail"
  elif [ -n "$gdir" ] && [ $rc -eq 1 ] && [ "$STRICT_GAME_DATA" -eq 0 ]; then
    record "$stage" WARN "$detail (not a gate failure without --strict-game-data)"
  else
    record "$stage" FAIL "$detail"
  fi
}

# The headless start. Never opens a window on the user's desktop and never plays sound: it runs
# on its own display (gamescope's headless backend, or a fresh Xvfb), with WAYLAND_DISPLAY unset,
# SDL forced to x11, SDL audio set to the dummy driver, and the XDG folders pointed into the logs.
stage_smoke() {
  if [ "$SMOKE" -eq 0 ]; then record smoke SKIP "not requested (--smoke)"; return; fi
  if ! should_run; then record smoke SKIP "an earlier stage failed"; return; fi
  local exe=$ROOT/build/linux-gcc/src/app/open1503
  if [ ! -x "$exe" ]; then record smoke SKIP "no build in build/linux-gcc"; return; fi
  local run=$LOGS/smoke
  mkdir -p "$run/xdg/data" "$run/xdg/state" "$run/xdg/config" "$run/xdg/cache" "$run/cwd" "$run/shots"
  cat > "$run/inner.sh" <<'EOF'
#!/usr/bin/env bash
# Runs inside the headless display. Refuses to start unless the display and audio are isolated.
unset WAYLAND_DISPLAY
export SDL_VIDEODRIVER=x11 SDL_VIDEO_DRIVER=x11 SDL_AUDIODRIVER=dummy SDL_AUDIO_DRIVER=dummy
case "${DISPLAY:-}" in
  ""|":0"|":0.0"|":1"|":1.0") echo "refusing to start: DISPLAY='${DISPLAY:-}' may be the desktop" >&2; exit 90 ;;
esac
echo "gate env: DISPLAY=$DISPLAY WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-unset} SDL_VIDEODRIVER=$SDL_VIDEODRIVER SDL_AUDIODRIVER=$SDL_AUDIODRIVER"
cd "$GATE_RUN/cwd" || exit 91
exec timeout -s INT "$GATE_TIMEOUT" "$GATE_EXE" "$@"
EOF
  chmod +x "$run/inner.sh"
  local env_common=(env -u WAYLAND_DISPLAY GATE_RUN="$run" GATE_EXE="$exe"
    XDG_DATA_HOME="$run/xdg/data" XDG_STATE_HOME="$run/xdg/state"
    XDG_CONFIG_HOME="$run/xdg/config" XDG_CACHE_HOME="$run/xdg/cache"
    PULSE_SERVER=unix:/nonexistent PIPEWIRE_REMOTE=/nonexistent)
  if [ -n "$GAME_DIR" ]; then env_common+=(ANNO1503_GAME_DIR="$GAME_DIR"); fi
  local how="" xvfb_pid="" disp=""
  # run_headless TIMEOUT LOG ARGS...: one game start on the chosen display.
  run_headless() {
    local t=$1 log=$2; shift 2
    if [ "$how" = gamescope ]; then
      "${env_common[@]}" GATE_TIMEOUT="$t" timeout $(( t + 30 )) \
        gamescope --backend headless -W 2560 -H 1440 -- "$run/inner.sh" "$@" > "$log" 2>&1
    else
      "${env_common[@]}" GATE_TIMEOUT="$t" DISPLAY="$disp" "$run/inner.sh" "$@" > "$log" 2>&1
    fi
  }
  if command -v gamescope > /dev/null 2>&1; then
    how=gamescope
  elif command -v Xvfb > /dev/null 2>&1; then
    local n
    for n in $(seq 140 199); do
      if [ ! -e "/tmp/.X11-unix/X$n" ] && [ ! -e "/tmp/.X$n-lock" ]; then disp=":$n"; break; fi
    done
    if [ -z "$disp" ]; then record smoke SKIP "no free X display for Xvfb"; return; fi
    Xvfb "$disp" -screen 0 2560x1440x24 -nolisten tcp > "$LOGS/xvfb.log" 2>&1 &
    xvfb_pid=$!
    sleep 2
    how="Xvfb $disp"
  else
    record smoke SKIP "neither gamescope nor Xvfb found"
    return
  fi
  local mp_ok=0 sm_ok=0 detail
  run_headless 120 "$LOGS/smoke-mp-self-test.log" --mp-self-test
  grep -q '^PASS: ' "$LOGS/smoke-mp-self-test.log" && mp_ok=1
  run_headless 300 "$LOGS/smoke-interactive.log" --window 2560x1440 --interactive-smoke "$run/shots"
  grep -q 'ALL CHECKS PASSED' "$LOGS/smoke-interactive.log" && sm_ok=1
  [ -n "$xvfb_pid" ] && kill "$xvfb_pid" 2> /dev/null
  local checks
  checks="$(grep -c '\[live-smoke\] PASS:' "$LOGS/smoke-interactive.log") passed, $(grep -c '\[live-smoke\] FAIL:' "$LOGS/smoke-interactive.log") failed"
  detail="on $how: mp-self-test $([ $mp_ok -eq 1 ] && echo PASS || echo FAIL), interactive-smoke $checks"
  # The screenshots are evidence for this run only; they can show game artwork, so they are not kept.
  rm -rf "$run/shots"
  if grep -q 'refusing to start' "$LOGS"/smoke-*.log; then
    record smoke FAIL "$detail; the launcher refused the display"
  elif [ $mp_ok -eq 1 ] && [ $sm_ok -eq 1 ]; then
    record smoke PASS "$detail"
  elif ! grep -q 'live-smoke' "$LOGS/smoke-interactive.log" && [ -z "$GAME_DIR" ]; then
    record smoke SKIP "$detail; the game did not start (no game folder found? pass --game-dir)"
  else
    record smoke FAIL "$detail; see smoke-*.log"
  fi
}

START=$(date +%s)
stage_build gcc-build linux-gcc
stage_ctest gcc-ctest linux-gcc
if [ "$QUICK" -eq 1 ]; then
  record clang-build SKIP "--quick"
  record clang-ctest SKIP "--quick"
  record asan-build SKIP "--quick"
  record asan-ctest SKIP "--quick"
  record game-data SKIP "--quick"
  record smoke SKIP "--quick"
else
  if [ "$NO_CLANG" -eq 1 ]; then
    record clang-build SKIP "--no-clang"
    record clang-ctest SKIP "--no-clang"
  else
    stage_build clang-build linux-clang
    stage_ctest clang-ctest linux-clang
  fi
  if [ "$NO_ASAN" -eq 1 ]; then
    record asan-build SKIP "--no-asan"
    record asan-ctest SKIP "--no-asan"
  else
    stage_build asan-build linux-asan
    # The GPU tests stay out of the ASan run, as in wsl_gate.sh: the Vulkan driver, loaded and
    # unloaded by every test, leaves a 256-byte allocation that LeakSanitizer reports from an
    # unnamed module, so all of them would fail for a leak outside this project. They run in the
    # GCC and Clang stages.
    stage_ctest asan-ctest linux-asan "" -E '^anno_render_gpu_tests\.'
  fi
  if [ -n "$GAME_DIR" ]; then
    if [ -d "$GAME_DIR" ]; then
      stage_ctest game-data linux-gcc "$GAME_DIR"
    else
      record game-data FAIL "game folder not found: $GAME_DIR"
    fi
  else
    record game-data SKIP "no --game-dir and no ANNO1503_GAME_DIR"
  fi
  stage_smoke
fi

note ""
note "summary ($(( $(date +%s) - START )) s)"
for r in "${RESULTS[@]}"; do note "  $r"; done
if [ ${#KNOWN[@]} -gt 0 ]; then
  note "known failures (not about Linux), from tools/test/linux_gate_known_failures.txt:"
  grep -v '^[[:space:]]*\(#\|$\)' "$KNOWN_FILE" | sed 's/^/  /' | tee -a "$SUMMARY"
fi
note "VERDICT: $([ $OVERALL -eq 0 ] && echo PASS || echo FAIL)"
exit $OVERALL
