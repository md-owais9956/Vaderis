#!/usr/bin/env bash
# Configure and build Vaderis (Linux/macOS). Usage: scripts/build.sh [Release|Debug]
set -euo pipefail
cd "$(dirname "$0")/.."
BUILD_TYPE="${1:-Release}"
GENERATOR=()
command -v ninja >/dev/null 2>&1 && GENERATOR=(-G Ninja)
cmake -S . -B build "${GENERATOR[@]}" -DCMAKE_BUILD_TYPE="$BUILD_TYPE"
cmake --build build --parallel
echo "Built: build/vaderis-server build/vaderis-cli build/vaderis-benchmark"
