#pragma once
// Counts live blocks, so the test can tell that a destroyed font gave everything back.
#include <cstddef>
#include <cstdlib>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
inline int hostLiveBlocks = 0;
inline void* heap_caps_malloc(size_t n, unsigned) {
  void* p = std::malloc(n);
  if (p) ++hostLiveBlocks;
  return p;
}
inline void heap_caps_free(void* p) {
  if (p) --hostLiveBlocks;
  std::free(p);
}
inline void* heap_caps_realloc(void* p, size_t n, unsigned) {
  if (!p) ++hostLiveBlocks;
  return std::realloc(p, n);
}
inline size_t heap_caps_get_free_size(unsigned) { return 8u * 1024u * 1024u; }
