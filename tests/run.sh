#!/bin/sh
# Runs Scion's regression tests (tests/cases.txt) under Wine or native Linux, from out/tests (tests/build.sh).
# Usage: sh tests/run.sh [FILTER]   FILTER: only the tests whose name contains it.
# Environment:
#   SCION              Path to scion / scion.exe (default: bin/scion.exe)
#   SCION_SKIP         Extended regular expression of test names to skip
#   SCION_TEST_TIMEOUT Per-test timeout in seconds (default: 180)
#   SCION_CASES        Path to cases file (default: tests/cases.txt)
#   SCION_TESTS_DIR    Working directory with built test binaries (default: out/tests)
#   SCION_FAIL_LOG_DIR Directory where full logs of failed tests are saved (default: <SCION_TESTS_DIR>/failed-logs)
#   JOBS               Parallel worker slots (default: nproc or 4)
#
# Internal self-test entry point (used by tests/test_runner.sh):
#   sh tests/run.sh --collect-only <res_dir> <count>

collect_results() {
  cr_dir=$1 cr_n=$2
  pass=0 fail=0 skip=0 i=0
  while [ $i -lt "$cr_n" ]; do
    i=$((i + 1))
    cr_file="$cr_dir/$i"
    cr_name="case #$i"
    [ -f "$cr_dir/$i.name" ] && cr_name=$(cat "$cr_dir/$i.name")
    if [ ! -f "$cr_file" ]; then
      echo "FAIL $cr_name (missing result file)"
      fail=$((fail + 1))
      continue
    fi
    if [ ! -s "$cr_file" ]; then
      echo "FAIL $cr_name (empty result file)"
      fail=$((fail + 1))
      continue
    fi
    first_line=$(head -n 1 "$cr_file")
    case "$first_line" in
      "OK   "*)
        pass=$((pass + 1))
        cat "$cr_file"
        ;;
      "FAIL "*)
        fail=$((fail + 1))
        cat "$cr_file"
        ;;
      "SKIP")
        skip=$((skip + 1))
        ;;
      "SKIP "*)   # the test itself said that it cannot run here (exit 77)
        skip=$((skip + 1))
        cat "$cr_file"
        ;;
      *)
        echo "FAIL $cr_name (invalid result file: $first_line)"
        fail=$((fail + 1))
        ;;
    esac
  done
  echo "passed: $pass, failed: $fail, skipped: $skip"
  return "$fail"
}

if [ "$1" = "--collect-only" ]; then
  collect_results "$2" "$3"
  exit $?
fi

cd "$(dirname "$0")/.." || exit 1
R=$(pwd)
SCION=${SCION:-$R/bin/scion.exe}
CASES_FILE=${SCION_CASES:-$R/tests/cases.txt}
TESTS_DIR=${SCION_TESTS_DIR:-$R/out/tests}
FAIL_LOG_DIR=${SCION_FAIL_LOG_DIR:-$TESTS_DIR/failed-logs}
TEST_TIMEOUT=${SCION_TEST_TIMEOUT:-180}

case $SCION in *.exe) RUN=wine;; *) RUN=;; esac   # SCION=bin/scion: the native Linux host, no Wine
[ -z "$RUN" ] || SCION_SKIP="${SCION_SKIP:+$SCION_SKIP|}library window"   # the Linux host's window of apps is not Wine's to run
# Run runner self-tests once on native runs (skipped inside test_runner.sh via SCION_NO_XVFB=1)
if [ -z "$RUN" ] && [ -z "$SCION_NO_XVFB" ] && [ -z "$1" ] && [ -f "$R/tests/test_runner.sh" ]; then
  sh "$R/tests/test_runner.sh" || exit 1
fi
# the native host's `scion install` writes .desktop files: into a scratch folder, not your desktop
[ -n "$RUN" ] || { XDG_DATA_HOME=$(mktemp -d); export XDG_DATA_HOME; }
cd "$TESTS_DIR" || { echo "$TESTS_DIR is missing: run tests/build.sh first"; exit 1; }
export WINEDEBUG=${WINEDEBUG:--all}
# a non-ASCII folder that is also %LOCALAPPDATA% (a user name like "Íñigo"): the host keeps paths as UTF-8 and used the ANSI Windows APIs
mkdir -p "ünï-日本/appdata" && cp hello_x86_64 hello_arm64 "ünï-日本/" 2>/dev/null
echo "not a program" > not-a-program.dmg   # what scion says about a file it cannot run
rm -rf "$FAIL_LOG_DIR"
mkdir -p "$FAIL_LOG_DIR"

if [ -z "$DISPLAY" ] && [ -z "$SCION_NO_XVFB" ]; then
  pgrep -f "Xvfb :88" >/dev/null || (Xvfb :88 -screen 0 1280x1024x24 -nolisten tcp >/dev/null 2>&1 &); sleep 2; export DISPLAY=:88
fi
# tests that move the pointer (XTest) and grab it get an X server each: DISPLAY=:N in cases.txt
if [ -z "$RUN" ] && [ -z "$SCION_NO_XVFB" ] && command -v Xvfb >/dev/null; then
  for d in $(grep -o 'DISPLAY=:[0-9]*' "$CASES_FILE" 2>/dev/null | cut -d: -f2 | sort -u); do
    pgrep -f "Xvfb :$d " >/dev/null || { (Xvfb :$d -screen 0 1280x1024x24 -nolisten tcp >/dev/null 2>&1 &); sleep 1; }
  done
fi
# a session bus for the tray (StatusNotifierItem) when there is none
if [ -z "$DBUS_SESSION_BUS_ADDRESS" ] && command -v dbus-daemon >/dev/null; then
  DBUS_SESSION_BUS_ADDRESS=$(dbus-daemon --session --fork --print-address=1 2>/dev/null) && export DBUS_SESSION_BUS_ADDRESS
fi
# a wineserver started without a display would hide the GPU from Vulkan
[ -n "$RUN" ] && { wineserver -k 2>/dev/null; wineserver -w 2>/dev/null; }

# Tests run in parallel, JOBS at a time (default: the number of CPUs); `scion install` and `scion uninstall` run last, in
# order. Each writes its result to $RES/<index>; they are reported in the order of cases.txt.
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
RES=$(mktemp -d); trap 'rm -rf "$RES"; [ -n "$RUN" ] || rm -rf "$XDG_DATA_HOME"' EXIT
mkfifo "$RES/slots"; exec 3<>"$RES/slots"; rm "$RES/slots"; i=0; while [ $i -lt "$JOBS" ]; do echo >&3; i=$((i + 1)); done   # one token per free slot

sanitize_name() {
  printf '%s' "$1" | tr -cs 'A-Za-z0-9._-' '_' | sed 's/^_//; s/_$//'
}

save_fail_log() {
  sf_idx=$1 sf_name=$2 sf_reason=$3 sf_rc=$4 sf_exp=$5 sf_dt=$6 sf_cmd=$7 sf_got=$8
  sf_safe=$(sanitize_name "$sf_name")
  sf_path="$FAIL_LOG_DIR/$(printf '%03d' "$sf_idx")-${sf_safe}.log"
  {
    echo "=== TEST FAILURE ==="
    echo "name:          $sf_name"
    echo "reason:        $sf_reason"
    echo "exit_code:     $sf_rc"
    echo "expected_exit: $sf_exp"
    echo "elapsed_s:     $sf_dt"
    echo "command:       $sf_cmd"
    echo "=== FULL OUTPUT ==="
    printf '%s\n' "$sf_got"
  } > "$sf_path"
  printf '%s' "$sf_path"
}

run_case() {  # INDEX NAME EXPECTED_OUT EXPECTED_EXIT ENV ARGS -> $RES/INDEX: OK, FAIL (with tail + log path) or SKIP
  c_idx=$1 c_name=$2 c_want=$3 c_exit=$4 c_env=$5 c_args=$6
  c_out="$RES/$c_idx"
  [ -n "$SCION_SKIP" ] && echo "$c_name" | grep -qE "$SCION_SKIP" && { echo SKIP > "$c_out"; return; }   # e.g. SCION_SKIP='Metal|MSL'
  eval "set -- $c_args"   # arguments may be "quoted"
  for c_a in "$@"; do case $c_a in apps/*) [ -e "$c_a" ] || { echo SKIP > "$c_out"; return; };; esac; done
  case $1 in
    install|uninstall|doctor|library|version|report) ;;
    *.app) [ -d "$1/Contents/MacOS" ] || { echo SKIP > "$c_out"; return; };;
    *) [ -e "$1" ] || { echo SKIP > "$c_out"; return; };;
  esac
  [ "$c_env" = - ] && c_env=
  # Only the native menu test drives the X pointer. Wine shares window IDs
  # through one wineserver, so its clients must stay on the same display.
  case "$RUN:$c_env" in
    wine:*DISPLAY=:*) c_env=$(printf '%s\n' "$c_env" | sed -E 's/(^| )DISPLAY=:[0-9]+( |$)/ /g');;
  esac
  t0=$(date +%s)
  got=$(env $c_env timeout -k 10 "$TEST_TIMEOUT" $RUN "$SCION" "$@" </dev/null 2>&1)
  rc=$?
  t1=$(date +%s)
  dt=$((t1 - t0))
  c_cmd="$RUN $SCION $c_args"

  if [ "$rc" -eq 124 ]; then
    logp=$(save_fail_log "$c_idx" "$c_name" "TIMEOUT after ${dt}s (limit ${TEST_TIMEOUT}s)" "$rc" "$c_exit" "$dt" "$c_cmd" "$got")
    { echo "FAIL $c_name (TIMEOUT after ${dt}s, log: $logp)"; echo "$got" | grep -v "^X connection" | tail -5 | sed 's/^/     /'; } > "$c_out"
  elif [ "$rc" -eq 77 ] && [ "$c_exit" -ne 77 ]; then
    echo "SKIP $c_name ($(echo "$got" | tail -1))" > "$c_out"
  elif [ "$rc" -ne "$c_exit" ]; then
    logp=$(save_fail_log "$c_idx" "$c_name" "unexpected exit code $rc (expected $c_exit)" "$rc" "$c_exit" "$dt" "$c_cmd" "$got")
    { echo "FAIL $c_name (exit $rc, expected $c_exit, ${dt}s, log: $logp)"; echo "$got" | grep -v "^X connection" | tail -30 | sed 's/^/     /'; } > "$c_out"
  else
    case "$got" in
      *"$c_want"*) echo "OK   $c_name (${dt}s)" > "$c_out";;
      *)
        logp=$(save_fail_log "$c_idx" "$c_name" "expected output substring not found: $c_want" "$rc" "$c_exit" "$dt" "$c_cmd" "$got")
        { echo "FAIL $c_name (output mismatch, exit $rc, ${dt}s, log: $logp)"; echo "$got" | grep -v "^X connection" | tail -5 | sed 's/^/     /'; } > "$c_out"
        ;;
    esac
  fi
}

trim() { sed 's/^ *//; s/ *$//'; }
n=0
queue() {  # NAME EXPECTED_OUT EXPECTED_EXIT ENV ARGS
  n=$((n + 1))
  printf '%s' "$1" > "$RES/$n.name"
  case $5 in install*|uninstall*|library*) printf '%s|%s|%s|%s|%s|%s\n' "$n" "$1" "$2" "$3" "$4" "$5" >> "$RES/serial"; return;; esac
  read -r _ <&3
  (run_case "$n" "$1" "$2" "$3" "$4" "$5" 3>&-; echo >&3) &
}

while IFS='|' read -r name want exp_exit envs args; do
  case $name in ''|'#'*) continue;; esac
  name=$(echo "$name" | trim)
  want=$(echo "$want" | trim)
  exp_exit=$(echo "$exp_exit" | trim)
  envs=$(echo "$envs" | trim)
  args=$(echo "$args" | trim)
  case $name in *"$1"*) ;; *) continue;; esac
  case "$name$envs$args" in
    *'{arch}'*) for a in x86_64 arm64; do
        queue "$(echo "$name" | sed "s/{arch}/$a/g")" "$want" "$exp_exit" "$(echo "$envs" | sed "s/{arch}/$a/g")" "$(echo "$args" | sed "s/{arch}/$a/g")"
      done;;
    *) queue "$name" "$want" "$exp_exit" "$envs" "$args";;
  esac
done < "$CASES_FILE"
wait
[ -f "$RES/serial" ] && while IFS='|' read -r i name want exp_exit envs args; do
  run_case "$i" "$name" "$want" "$exp_exit" "$envs" "$args" 3>&-
done < "$RES/serial"

collect_results "$RES" "$n"
exit $?
