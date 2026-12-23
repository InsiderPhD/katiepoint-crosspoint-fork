#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build/ttf_font"
FONT_LIB="$ROOT_DIR/freeink-sdk/libs/font/FreeInkFont"
mkdir -p "$BUILD_DIR"

# The PSRAM boards' flags (platformio.ini), with sanitizers: font files are user data.
FLAGS=(-O1 -g -fsanitize=address,undefined -DBOARD_HAS_PSRAM -DFREEINK_FONT_ENABLE_AUTOHINT=1 -DFREEINK_FONT_ENABLE_CFF=1
  -I"$ROOT_DIR/test/ttf_font/stubs" -I"$ROOT_DIR/lib/EpdFont" -I"$ROOT_DIR/lib/Utf8" -I"$ROOT_DIR/lib/DevicePolicy"
  -I"$FONT_LIB/include" -I"$FONT_LIB/third_party/freetype/include")

pids=()
for source in "$FONT_LIB"/src/freetype/*.c "$FONT_LIB/src/FontAlloc.c"; do
  cc "${FLAGS[@]}" -w -c "$source" -o "$BUILD_DIR/$(basename "$source" .c).o" &
  pids+=($!)
done
for source in "$FONT_LIB"/src/{FtFont,Gsub,Gpos}.cpp "$ROOT_DIR"/lib/EpdFont/{TtfEpdFont,EpdFont,EpdFontFamily}.cpp \
  "$ROOT_DIR/lib/Utf8/Utf8.cpp" "$ROOT_DIR/test/ttf_font/TtfFontTest.cpp"; do
  c++ "${FLAGS[@]}" -std=c++20 -Wall -Wextra -c "$source" -o "$BUILD_DIR/$(basename "$source" .cpp).o" &
  pids+=($!)
done
for pid in "${pids[@]}"; do wait "$pid"; done

c++ "${FLAGS[@]}" "$BUILD_DIR"/*.o -o "$BUILD_DIR/TtfFontTest"
"$BUILD_DIR/TtfFontTest" "$ROOT_DIR/lib/EpdFont/builtinFonts/source" "$BUILD_DIR"
