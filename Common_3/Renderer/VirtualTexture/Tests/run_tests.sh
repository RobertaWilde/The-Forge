#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/../../../.." && pwd)"
BUILD_DIR="${TMPDIR:-/tmp}/forge_virtual_texture_tests"

mkdir -p "$BUILD_DIR"

${CXX:-g++} -std=c++14 -O2 -Wall -Wextra -Werror \
    -I"$ROOT_DIR" \
    "$SCRIPT_DIR/VirtualTextureTests.cpp" \
    "$SCRIPT_DIR/../VirtualTexture.cpp" \
    -pthread \
    -o "$BUILD_DIR/virtual_texture_tests"

"$BUILD_DIR/virtual_texture_tests"

