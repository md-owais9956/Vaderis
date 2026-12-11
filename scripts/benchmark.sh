#!/usr/bin/env bash
# Starts a throwaway server (no persistence) and benchmarks it.
# Usage: scripts/benchmark.sh [extra vaderis-benchmark args, e.g. -c 50 -n 200000]
set -euo pipefail
cd "$(dirname "$0")/.."
[ -x build/vaderis-benchmark ] || scripts/build.sh
PORT=6390
./build/vaderis-server --port "$PORT" --persistence no --log-level warning &
SERVER_PID=$!
trap 'kill -TERM "$SERVER_PID" 2>/dev/null; wait "$SERVER_PID" 2>/dev/null || true' EXIT
sleep 0.5
./build/vaderis-benchmark -p "$PORT" "$@"
