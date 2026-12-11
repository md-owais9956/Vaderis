#!/usr/bin/env bash
# Build (if needed) and run unit + integration tests. Usage: scripts/run_tests.sh [unit|integration]
set -euo pipefail
cd "$(dirname "$0")/.."
[ -x build/vaderis-server ] || scripts/build.sh
if [ $# -gt 0 ]; then
  ctest --test-dir build -L "$1" --output-on-failure
else
  ctest --test-dir build --output-on-failure
fi
