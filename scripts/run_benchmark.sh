#!/bin/sh
# Builds a Release binary, starts a native server with a fresh temporary data
# directory, runs the C++ benchmark and stops the server. Usage:
#   scripts/run_benchmark.sh [extra mail_benchmark options]
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build-release --parallel 2 >/dev/null
DATA="$(mktemp -d)"
mkdir -p results
./build-release/mail_server --config config/bench.conf --data-dir "$DATA" > results/benchmark_server.log 2>&1 &
SERVER=$!
trap 'kill -INT $SERVER 2>/dev/null; wait $SERVER 2>/dev/null; rm -rf "$DATA"' EXIT
sleep 1
if ! kill -0 $SERVER 2>/dev/null; then
  echo "benchmark server did not start:" >&2
  cat results/benchmark_server.log >&2
  exit 1
fi
{
  echo "date: $(date -u '+%Y-%m-%dT%H:%M:%SZ')"
  echo "machine: $(sysctl -n machdep.cpu.brand_string 2>/dev/null || uname -m), $(($(sysctl -n hw.memsize 2>/dev/null || echo 0)/1073741824)) GB RAM"
  echo "os: $(sw_vers -productName 2>/dev/null) $(sw_vers -productVersion 2>/dev/null) $(uname -m)"
  echo "compiler: $(c++ --version | head -1)"
  echo "build: Release (-O3), native (no Docker), loopback 127.0.0.1, server log level warn"
  echo "data dir: temporary directory outside the project (not synced)"
  echo "load average before run: $(sysctl -n vm.loadavg 2>/dev/null || uptime)"
  echo "options: $*"
} > results/benchmark_environment.txt
./build-release/mail_benchmark --port 2625 --raw results/benchmark_raw.csv --summary results/benchmark_summary.csv "$@"
