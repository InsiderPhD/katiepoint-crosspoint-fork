#pragma once
#include <cstdio>
inline bool hostLogQuiet = false;  // damaged fonts log once per bad glyph
#define LOG_ERR(tag, fmt, ...) (hostLogQuiet ? 0 : std::printf("  [" tag "] " fmt "\n", ##__VA_ARGS__))
#define LOG_DBG(tag, fmt, ...) ((void)0)
