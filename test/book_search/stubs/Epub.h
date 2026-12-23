#pragma once
// Host-test stand-in for lib/Epub/Epub.h: in-memory spine items, streamed in
// small chunks so matches straddle chunk boundaries.
#include <Print.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

class Epub {
 public:
  explicit Epub(std::vector<std::string> chapters) : chapters(std::move(chapters)) {}
  int getSpineItemsCount() const { return static_cast<int>(chapters.size()); }
  bool readSpineItemContentsToStream(const int spineIndex, Print& out, const size_t chunkSize,
                                     const bool allowEarlyStop = false) const {
    if (spineIndex < 0 || spineIndex >= getSpineItemsCount()) return false;
    const std::string& xhtml = chapters[spineIndex];
    const size_t step = chunkSize < 7 ? chunkSize : 7;
    for (size_t pos = 0; pos < xhtml.size(); pos += step) {
      const size_t n = xhtml.size() - pos < step ? xhtml.size() - pos : step;
      if (out.write(reinterpret_cast<const uint8_t*>(xhtml.data()) + pos, n) < n) return allowEarlyStop;
    }
    return true;
  }

 private:
  std::vector<std::string> chapters;
};
