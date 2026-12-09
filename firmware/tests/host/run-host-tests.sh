#!/usr/bin/env bash
# run-host-tests.sh - build and run the firmware unit tests on THIS PC.
#
# No board, no flashing, no Arduino core: the real module sources are
# compiled for the host against firmware/tests/host/Arduino.h.
#
# Compiler discovery, in order:
#   1. $CXX (e.g. CXX=clang++)
#   2. g++ or clang++ on PATH
#   3. Docker, using $HOST_TEST_IMAGE (default php:8.3-cli, which ships g++)
#
# Usage:  firmware/tests/host/run-host-tests.sh [--docker]
# Exit:   0 = all checks passed, 1 = failures, 2 = no compiler found.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
image="${HOST_TEST_IMAGE:-php:8.3-cli}"
force_docker=0
[ "${1:-}" = "--docker" ] && force_docker=1

sources=(
  "$here/test_main.cpp"
  "$repo/firmware/mega-controller/protocol.cpp"
  "$repo/firmware/mega-controller/thermistor.cpp"
  "$repo/firmware/mega-controller/safety.cpp"
  "$repo/firmware/mega-controller/state_machine.cpp"
  "$repo/firmware/mega-controller/fan.cpp"
  "$repo/firmware/mega-controller/pid.cpp"
)

run_native() {
  local cxx="$1"
  local out
  out="$(mktemp -d)/host-tests"
  echo "== compiler: $("$cxx" --version | head -n 1)"
  "$cxx" -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter \
    -DF_CPU=16000000UL \
    -I "$here" \
    -I "$repo/firmware/mega-controller" \
    -I "$repo/firmware/esp32-gateway" \
    -o "$out" "${sources[@]}"
  echo "== running: $out"
  "$out"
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
  # MSYS/Git Bash needs the path converted for -v; cygpath exists there.
  mount="$repo"
  if command -v cygpath >/dev/null 2>&1; then mount="$(cygpath -w "$repo")"; fi
  # MSYS_NO_PATHCONV stops Git Bash from rewriting /w and the -v source.
  MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' \
    docker run --rm -v "$mount:/w" -w /w "$image" \
    bash /w/firmware/tests/host/run-host-tests.sh
  exit $?
fi

cat <<'EOF'
NO HOST COMPILER FOUND - tests NOT RUN.
Install one of:
  * Git Bash / MSYS2:  pacman -S mingw-w64-ucrt-x86_64-gcc
  * scoop (Windows):   scoop install gcc
  * WSL Ubuntu:        sudo apt install build-essential
  * or Docker Desktop with any image that ships g++ (HOST_TEST_IMAGE=...)
Then re-run: firmware/tests/host/run-host-tests.sh
EOF
exit 2
