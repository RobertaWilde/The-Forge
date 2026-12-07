#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${TMPDIR:-/tmp}/forge_frame_graph_tests"

mkdir -p "$BUILD_DIR"

${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -Wpedantic -Wshadow -Werror \
    "$SCRIPT_DIR/FrameGraphTests.cpp" \
    "$SCRIPT_DIR/../FrameGraph.cpp" \
    -o "$BUILD_DIR/frame_graph_tests"

"$BUILD_DIR/frame_graph_tests"
