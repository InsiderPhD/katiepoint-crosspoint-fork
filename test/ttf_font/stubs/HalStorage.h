#pragma once
// Host stand-in for the HAL: the few calls TtfEpdFont::addSource() makes.
#include <cstdio>

struct FsFile {
  std::FILE* f = nullptr;
  size_t size() {
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::rewind(f);
    return static_cast<size_t>(n);
  }
  int read(void* out, size_t n) { return static_cast<int>(std::fread(out, 1, n, f)); }
  void close() {
    if (f) std::fclose(f);
    f = nullptr;
  }
};
struct HostStorage {
  bool openFileForRead(const char*, const char* path, FsFile& file) {
    file.f = std::fopen(path, "rb");
    return file.f != nullptr;
  }
};
inline HostStorage Storage;
