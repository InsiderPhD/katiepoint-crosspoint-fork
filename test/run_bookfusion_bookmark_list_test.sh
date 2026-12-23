#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/bookfusion_bookmark_list"
BINARY="$BUILD_DIR/BookFusionBookmarkListTest"

mkdir -p "$BUILD_DIR"

SOURCES=(
  "$ROOT_DIR/test/bookfusion_bookmark_list/BookFusionBookmarkListTest.cpp"
  "$ROOT_DIR/lib/JsonParser/StreamingJsonParser.cpp"
  "$ROOT_DIR/lib/Utf8/Utf8.cpp"
)

CXXFLAGS=(
  -std=c++20
  -O2
  -Wall
  -Wextra
  -pedantic
  -I"$ROOT_DIR"
  -I"$ROOT_DIR/lib"
  -I"$ROOT_DIR/lib/JsonParser"
  -I"$ROOT_DIR/lib/Utf8"
  -I"$ROOT_DIR/lib/BookFusionSync"
)

c++ "${CXXFLAGS[@]}" "${SOURCES[@]}" -o "$BINARY"

"$BINARY" "$@"
