#!/bin/sh
# Orchestrates the Docker integration test. All test logic is in C++
# (tests/integration/docker_integration_test.cpp); this script only starts,
# replaces and stops containers.
set -eu
cd "$(dirname "$0")/../docker"
C="docker compose -f compose.yaml"

$C down -v --remove-orphans >/dev/null 2>&1 || true
echo "== Building image (compiles and runs ctest inside the build stage)"
$C build
echo "== Starting server container"
$C up -d mailserver
echo "== Phase 1: deliver"
$C run --rm tester --phase deliver
echo "== Destroying and re-creating the server container (volume kept)"
$C rm -sf mailserver
$C up -d mailserver
echo "== Phase 2: verify persistence and consistency"
$C run --rm tester --phase verify
echo "== Cleaning up"
$C down -v
echo "Docker integration test PASSED"
