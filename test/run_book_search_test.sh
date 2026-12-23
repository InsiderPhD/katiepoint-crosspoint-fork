#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/book_search"
BINARY="$BUILD_DIR/BookSearchTest"

mkdir -p "$BUILD_DIR"

# The book_search stubs (multi-chapter Epub) come first; Print/Logging are shared
# with the highlight finder's.
INCLUDES=(
  -I"$ROOT_DIR/test/book_search/stubs"
  -I"$ROOT_DIR/test/highlight_offset_finder/stubs"
  -I"$ROOT_DIR/src"
  -I"$ROOT_DIR/src/util"
)

c++ -std=c++20 -O2 -Wall -Wextra "${INCLUDES[@]}" \
  "$ROOT_DIR/test/book_search/BookSearchTest.cpp" \
  "$ROOT_DIR/src/util/BookSearch.cpp" \
  -o "$BINARY"

"$BINARY" "$@"
