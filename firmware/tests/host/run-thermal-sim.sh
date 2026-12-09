#!/usr/bin/env bash
# run-thermal-sim.sh - build and run the closed-loop thermal simulator.
#
# Runs the REAL pid.cpp and safety.cpp against the first-order plus dead-time
# plant fitted to the 2026-12-09 bench telemetry.  No board, no flashing, no
# serial port.
#
# Compiler discovery, in order:
#   1. $CXX (e.g. CXX=clang++)
#   2. g++ or clang++ on PATH
#   3. Docker, using $HOST_TEST_IMAGE (default php:8.3-cli, which ships g++)
#
# Usage:  firmware/tests/host/run-thermal-sim.sh [--docker]
# Exit:   0 = every acceptance check passed, 1 = failures, 2 = no compiler.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
image="${HOST_TEST_IMAGE:-php:8.3-cli}"
force_docker=0
[ "${1:-}" = "--docker" ] && force_docker=1

sources=(
  "$here/sim_thermal.cpp"
  "$repo/firmware/mega-controller/pid.cpp"
  "$repo/firmware/mega-controller/safety.cpp"
)

run_native() {
  local cxx="$1"
  local out
  out="$(mktemp -d)/thermal-sim"
  echo "== compiler: $("$cxx" --version | head -n 1)"
  "$cxx" -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter \
    -DF_CPU=16000000UL \
    -I "$here" \
    -I "$repo/firmware/mega-controller" \
    -o "$out" "${sources[@]}"
  echo "== running: $out ${SIM_ARGS:-}"
  # shellcheck disable=SC2086
  "$out" ${SIM_ARGS:-}
  local rc=$?
  rm -rf "$(dirname "$out")"
  return $rc
}

if [ "$force_docker" -eq 0 ]; then
  if [ -n "${CXX:-}" ] && command -v "$CXX" >/dev/null 2>&1; then
    run_native "$CXX"
    exit $?
  fi
  for c in g++ clang++; do
    if command -v "$c" >/dev/null 2>&1; then
      run_native "$c"
      exit $?
    fi
  done
fi

if command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
  echo "== no host compiler on PATH: running inside docker image '$image'"
  mount="$repo"
  if command -v cygpath >/dev/null 2>&1; then mount="$(cygpath -w "$repo")"; fi
  MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' \
    docker run --rm -e SIM_ARGS="${SIM_ARGS:-}" -e SIM_TRACE="${SIM_TRACE:-}" \
    -v "$mount:/w" -w /w "$image" \
    bash /w/firmware/tests/host/run-thermal-sim.sh
  exit $?
fi

echo "NO HOST COMPILER FOUND - the simulator was NOT run."
exit 2
